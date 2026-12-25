/* Command-line entry for adb-shell bring-up on the device:
 *   void-arm64 --game DIR --data DIR --images DIR [--selftest] [-v]
 * The APK uses the same initialization through void_game_main. */
#define _GNU_SOURCE
#include "host.h"
#include "session_log.h"
#include "input.h"
#include "touch.h"
#include "touch_combat.h"
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int void_modules_start(void);
void void_shadow_redraw_init(void); /* shadow_redraw.c: the static shadow countdown */
void void_map_warmup_init(void); /* map_warmup_native.c: the warm-up behind a map load */
void void_first_open_tooltip_init(void); /* first_open_tooltip.c: the layout of a tooltip's text */
void void_highlight_init(void);   /* highlight.c: the map's object highlight without its per-frame rebuild */
void void_log_system_info(void);  /* core.c: the device and the engine build */

void void_files_std_init(void);
static int exiting;
static int enumerated_devices;

static void_fn original_hero_quick_combat;

static int sanctuary_ref_live(uint32_t object)
{
    if (!object || !void_vm_readable(object, 8)) return 0;
    uint32_t bases = MEM32(object + 4);
    if (!void_vm_readable(bases, 8)) return 0;
    uint32_t ref = object + 4 + MEM32(bases + 4);
    return void_vm_readable(ref, 8) && !(MEM32(ref + 4) & 0x80000000u);
}

static void hero_quick_combat(void)
{
    uint32_t hero = g_ecx;
    original_hero_quick_combat();
#if HOMM5_LEGACY_UI
    const uint32_t holder_offset = 0x1BC;
#else
    const uint32_t holder_offset = 0x1D4;
#endif
    /* The leaf is also IPlayer's getter in 1.6/2.1; only a sheltered IHero opts out. */
    if (!(g_eax & 255u) || !void_vm_readable(hero, holder_offset + 4) ||
        MEM32(hero) != 0x00E7E484u || !sanctuary_ref_live(hero)) return;
    uint32_t holder = MEM32(hero + holder_offset);
    if (void_vm_readable(holder, 8) && MEM32(holder) == 0x00E7D6D8u && sanctuary_ref_live(holder))
        g_eax &= ~255u;
}

static void sanctuary_quick_combat_init(void)
{
    if (original_hero_quick_combat) return;
    original_hero_quick_combat = void_dispatch_find(0x00B5AB50u);
    if (original_hero_quick_combat) void_dispatch_add(0x00B5AB50u, hero_quick_combat);
}

/* Battle-start camera turn: after deployment (and at the start of a duel) the combat
   camera operator (pose with FOV 54 and far plane 500; the adventure camera uses
   50 / 1000) eases its yaw by about pi/2 in CCameraOperator::Update. Its timestamp
   does not advance there, so the ease steps a fixed 50 ms per rendered frame and is
   slow at low FPS. A large angle-only glide of that operator (camera+0x70 pose ->
   operator+0x118 target) follows a smoothstep curve on a real-time clock
   (CAMERA_TURN_SECONDS, capped at 100 ms per update). The native update still
   handles every other field. Small user-driven rotations keep their original ease.
   (gen75 snapped the pose to the
   target instead; that removed the smooth turn, owner 2026-12-15.) */
#define CAMERA_TURN_SECONDS 0.75
#define CAMERA_TURN_STEP_MAX 0.1
#if defined(HOMM5_EDITION)
#define CAMDIAG_HOF (HOMM5_EDITION[0] == 'h')
#define CAMDIAG_VANILLA (HOMM5_EDITION[0] == 'v')
#else
#define CAMDIAG_HOF 0
#define CAMDIAG_VANILLA 0
#endif
static void_fn original_camera_update;

static float camera_absf(float v) { return v < 0 ? -v : v; }

static double camera_now_seconds(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* Each entry owns one combat yaw until the camera or destination changes. */
#define CAMERA_TURN_SLOTS 4
static struct camera_turn {
    uint32_t op, camera;
    float start, goal, yaw;
    double last, elapsed;
    unsigned frames, trace, step_logs;
} camera_turns[CAMERA_TURN_SLOTS];

static void camera_turn_end(struct camera_turn *t, const char *reason)
{
    if (t->trace)
        void_log("[combat] battle camera turn %s op=%08X frames=%u elapsed=%.3f",
                 reason, t->op, t->frames, t->elapsed);
    t->op = 0;
}

static float yaw_delta(float to, float from)
{
    return remainderf(to - from, 6.283185307179586f);
}

static void camera_update_snap(void)
{
    uint32_t op = g_ecx;
    uint32_t camera = void_vm_readable(op, 0x140) ? MEM32(op + 0x114) : 0;
    uint32_t table = CAMDIAG_HOF ? 0x00DF5C94u : CAMDIAG_VANILLA ? 0x00E20D2Cu : 0x00E44224u;
    int live = camera && void_vm_writable(camera, 0x19C) && MEM32(camera) == table;
    uint32_t pos = camera + 0x70, tgt = op + 0x118;
    int lens = live && camera_absf(MEMF(tgt + 16) - 54) < .01f &&
                      camera_absf(MEMF(tgt + 24) - 500) < .5f;
    float before = live ? MEMF(pos + 8) : 0, goal = live ? MEMF(tgt + 8) : 0;
    double now = camera_now_seconds();
    struct camera_turn *t = NULL, *slot = NULL;
    for (unsigned i = 0; i < CAMERA_TURN_SLOTS; ++i) {
        struct camera_turn *s = &camera_turns[i];
        if (op && s->op == op) { t = s; break; }
        if (!slot || !s->op || (slot->op && s->last < slot->last)) slot = s;
    }
    const char *reason = NULL;
    if (t) {
        if (!live || t->camera != camera) reason = "owner";
        else if (!lens) reason = "lens";
        else if (!(fabsf(yaw_delta(goal, t->goal)) <= .005f)) reason = "retarget";
        else if (!(fabsf(yaw_delta(before, t->yaw)) <= .005f)) reason = "external-pose";
        if (reason) { camera_turn_end(t, reason); t = NULL; }
    }
    if (!t && !reason && lens && fabsf(yaw_delta(goal, before)) >= 1) {
        int pure = 1;
        for (unsigned i = 0; i < 10; ++i)
            if (i != 2 && !(fabsf(MEMF(pos + 4*i) - MEMF(tgt + 4*i)) < .05f)) pure = 0;
        if (pure && slot && (!slot->op || now - slot->last > .5)) {
            static unsigned traced;
            t = slot;
            if (t->op) camera_turn_end(t, "evicted");
            *t = (struct camera_turn){.op=op, .camera=camera, .start=before, .yaw=before,
                                      .goal=goal, .last=now};
            if (traced < 8) t->trace = ++traced;
            if (t->trace) {
                void_log("[combat] battle camera turn glide op=%08X yaw %.4f -> %.4f", op, before, goal);
            }
        }
    }
    original_camera_update();
    if (!t) return;
    if (!void_vm_readable(op, 0x140) || MEM32(op + 0x114) != camera ||
        !void_vm_writable(camera, 0x19C) || MEM32(camera) != table) {
        camera_turn_end(t, "owner");
        return;
    }
    if (!(fabsf(MEMF(tgt + 16) - 54) < .01f && fabsf(MEMF(tgt + 24) - 500) < .5f)) {
        camera_turn_end(t, "lens");
        return;
    }
    goal = MEMF(tgt + 8);
    if (!(fabsf(yaw_delta(goal, t->goal)) <= .005f)) {
        camera_turn_end(t, "retarget");
        return;
    }
    double dt = now - t->last;
    t->last = now;
    /* A held entrance can take longer than the entire glide. Start its
       visible clock when the first fitted battle picture is released. */
    int pending = void_touch_duel_entry_pending(camera);
    if (!pending)
        t->elapsed += fmin(CAMERA_TURN_STEP_MAX, fmax(0, dt));
    ++t->frames;
    double p = fmin(1, t->elapsed / CAMERA_TURN_SECONDS);
    float native = MEMF(pos + 8);
    /* Keep the original direction across the +/-pi shortest-arc tie. */
    float arc = yaw_delta(t->goal, t->start) + yaw_delta(goal, t->goal);
    t->yaw = p == 1 ? goal : t->start + arc * (float)(p*p*(3 - 2*p));
    /* ICamera::SetPose (+58) copies Pose to +70 and +174 in all three engines. */
    MEMF(camera + 0x78) = MEMF(camera + 0x17C) = t->yaw;
    if (!pending && t->trace && (void_verbose ? t->step_logs < 96 : t->trace <= 2 && t->step_logs < 12)) {
        ++t->step_logs;
        void_log("[turn-step] op=%08X camera=%08X now=%.6f n=%u dt=%.3f t=%.3f in=%.5f native=%.5f out=%.5f",
                 op, camera, now, t->frames, dt, t->elapsed, before, native, t->yaw);
    }
    if (p == 1) camera_turn_end(t, "done");
}

static void camera_diag_init(void)
{
    if (original_camera_update) return;
    uint32_t update = CAMDIAG_HOF ? 0x00763640u : CAMDIAG_VANILLA ? 0x00768770u : 0x007D4EE0u;
    original_camera_update = void_dispatch_find(update);
    if (original_camera_update) void_dispatch_add(update, camera_update_snap);
    void_log("[combat] camera turn snap %s %08X", original_camera_update ? "hooked" : "not hooked", update);
}

static void enumerate_test_callback(void)
{
    if (MEM32(g_esp + 4) || !void_vm_readable(MEM32(g_esp + 8), 1) || MEM32(g_esp + 16) != 0x12345678u)
        void_fatal("DirectSound enumeration callback arguments invalid");
    ++enumerated_devices;
    g_eax = 1;
    g_esp += 20;
}

static void sound_api_test(void)
{
    uint32_t module = void_module_load("dsound.dll"), out = void_galloc(4);
    uint32_t name = void_gstrdup("DirectSoundCreate");
    uint32_t create = void_module_proc(module, name), args[3] = {0, out, 0};
    void_gfree(name);
    if (!create || void_call_guest(create, 3, args, 1) || !MEM32(out)) void_fatal("DirectSoundCreate selftest failed");
    uint32_t object = MEM32(out), release = MEM32(MEM32(object) + 8);
    void_call_guest(release, 1, &object, 1);
    void_gfree(out);
    name = void_gstrdup("DirectSoundEnumerateA");
    uint32_t enumerate = void_module_proc(module, name);
    void_gfree(name);
    uint32_t enumeration[2] = {void_thunk(enumerate_test_callback, "enumerate_test_callback"), 0x12345678u};
    if (!enumerate || void_call_guest(enumerate, 2, enumeration, 1) || enumerated_devices != 1)
        void_fatal("DirectSoundEnumerateA selftest failed");
    void_log("[selftest] DirectSound legacy creation, release and stdcall enumeration PASS");
}

static void uuid_api_test(void)
{
    uint32_t module = void_module_load("rpcrt4.dll"), out = void_galloc(32);
    uint32_t name = void_gstrdup("UuidCreate"), create = void_module_proc(module, name);
    void_gfree(name);
    for (uint32_t p = out; p < out + 32; p += 16) {
        if (!create || void_call_guest(create, 1, &p, 1) || (MEM8(p + 7) & 0xF0) != 0x40 ||
            (MEM8(p + 8) & 0xC0) != 0x80) void_fatal("UuidCreate selftest failed");
    }
    if (!memcmp(GPTR(out), GPTR(out + 16), 16)) void_fatal("UuidCreate repeated its output");
    void_gfree(out);
    void_log("[selftest] UuidCreate guest ABI, GUID layout and entropy PASS");
}

void void_process_exit(uint32_t code, int run_detach)
{
    if (!exiting && run_detach) {
        exiting = 1;
        void_modules_detach_all(1);
    }
    void_session_finish();
    void_log("[void] process exit %u", code);
    void_log_flush();
#ifdef VOID_ANDROID_APP
    void void_android_process_exit(void);
    void_android_process_exit();
#endif
    _exit((int)code);
}

int void_game_main(const char *game, const char *data, const char *images, int selftest)
{
    void_install_fault_handlers();
    mkdir(data, 0775);
    char log_path[1024];
    snprintf(log_path, sizeof log_path, "%s/homm5.log", data);
    void_log_open(log_path);
    void_log("[void] Heroes V ARM64 static host: game=%s data=%s images=%s", game, data, images);
#ifdef __ANDROID__
    void_log_system_info();
#endif
    void_core_fight_report();
    if (!void_guest_reserve()) return 65;
    void_threads_init();
    void_dispatch_init();
    if (!void_files_init(game, data)) return 66;
    void_shadow_redraw_init();      /* hooks beside those of void_dispatch_init; its marker file needs the data folder */
    void_map_warmup_init();         /* the warm-up behind a map load, CGameView slot 0x50 (map_warmup_native.c) */
    void_first_open_tooltip_init(); /* a tooltip's unchanged text is not laid out again (first_open_tooltip.c) */
    void_files_std_init();
    if (!void_modules_init(images)) return 67;
    void_machine_enter();
    int code;
    if (!void_modules_start()) return 68;
    uint32_t base = void_module_exe_base();
    uint32_t entry = base + MEM32(base + MEM32(base + 0x3C) + 0x28);
    if (selftest) {
        sound_api_test();
        uuid_api_test();
        d3d_device_lifecycle_selftest();
        code = void_dispatch_find(entry) ? 0 : 71;
        void_log("[selftest] imports and process TLS initialized; entry %08X, result %d", entry, code);
    } else {
        sanctuary_quick_combat_init();
        camera_diag_init();
        void_combat_ai_trace_init();
        void_touch_engine_init();
        void_highlight_init();
        void_input_script_start();
        void_log("[void] starting lifted H5_Game.exe at %08X", entry);
        code = (int)void_call_guest(entry, 0, NULL, 1);
        void_log("[void] H5_Game.exe entry returned %d", code);
    }
    void_machine_leave();
    void_touch_battle_shutdown();
    void_log_flush();
    return code;
}

#ifndef VOID_ANDROID_APP
int main(int argc, char **argv)
{
    const char *game = "/sdcard/HeroesV/game", *data = "/sdcard/HeroesV/userdata";
    const char *images = "/sdcard/HeroesV/lifted";
    int selftest = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strcmp(argv[i], "--data") && i + 1 < argc) data = argv[++i];
        else if (!strcmp(argv[i], "--images") && i + 1 < argc) images = argv[++i];
        else if (!strcmp(argv[i], "--selftest")) selftest = 1;
        else if (!strcmp(argv[i], "-v")) void_verbose = 1;
        else { fprintf(stderr, "unknown option %s\n", argv[i]); return 64; }
    }
    setvbuf(stderr, NULL, _IONBF, 0);
    int code = void_game_main(game, data, images, selftest);
    void_process_exit((uint32_t)code, 0);
    return code;
}
#endif
