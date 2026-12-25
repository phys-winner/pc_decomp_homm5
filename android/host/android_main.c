#define PORT_ADPF_IMPLEMENTATION
#include "port_adpf.h"
/* Android application glue: JNI from GameActivity, the native window, the
 * game thread, touch input in DirectInput scan codes, and AAudio output for
 * the DirectSound mixer. */
#ifdef VOID_ANDROID_APP
#define _GNU_SOURCE
#include "host.h"
#include "input.h"
#include "native_mode.h"
#include "touch.h"
#include <aaudio/AAudio.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <math.h>
#include <time.h>
#include <unistd.h>

int void_game_main(const char *game, const char *data, const char *images, int selftest);
void void_process_exit(uint32_t code, int run_detach);
void d3d_gl_combat_route(const float *route, unsigned count);
/* android/render/h5r_route.c: the native renderers draw the same route. Weak: only the APK engine of
 * Tribes of the East links them; in the other engines this stub keeps the call a no-op. */
__attribute__((weak)) void h5r_combat_route(const float *route, unsigned count) { (void)route; (void)count; }

static ANativeWindow *window;
static pthread_mutex_t window_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t window_cond = PTHREAD_COND_INITIALIZER;
static int display_width, display_height;
static pthread_t game_thread;
static int game_started;
static char game_dir[512], data_dir[512], images_dir[512];
static JavaVM *jvm;
static jobject activity;
static int return_to_launcher;
static int game_switch_requested;
/* UI attachment invalidation is shared; the last sent state stays on the game thread. */
static uint64_t firmware_activity_generation;

void void_android_return_to_launcher(void) { return_to_launcher = 1; }

static void android_ui_callback(const char *name)
{
    if (!jvm || !activity) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (env) {
        jmethodID method = (*env)->GetStaticMethodID(env, (jclass)activity, name, "()V");
        if (method) (*env)->CallStaticVoidMethod(env, (jclass)activity, method);
        if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); void_log("[input] Java callback %s failed", name); }
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

/* Firmware hints only; called after the existing screen lookup, without guest calls. */
void void_android_firmware_game_state(int loading, int mode)
{
    static int sent = -1;
    static uint64_t sent_generation;
    uint64_t generation = __atomic_load_n(&firmware_activity_generation, __ATOMIC_ACQUIRE);
    int state = (loading ? 8 : 0) | mode;
    if (!jvm || !activity || (state == sent && generation == sent_generation)) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (env) {
        jmethodID method = (*env)->GetStaticMethodID(env, (jclass)activity, "onFirmwareGameState", "(ZI)V");
        if (method) (*env)->CallStaticVoidMethod(env, (jclass)activity, method,
            loading ? JNI_TRUE : JNI_FALSE, (jint)mode);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        else if (method) { sent = state; sent_generation = generation; }
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

void void_android_gamepad_help(void) { android_ui_callback("onGamepadHelp"); }
void void_android_switch_game(void) { android_ui_callback("onSwitchGame"); }

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeRequestGameSwitch(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    __atomic_store_n(&game_switch_requested, 1, __ATOMIC_RELEASE);
}

int void_android_take_game_switch(void)
{
    return __atomic_exchange_n(&game_switch_requested, 0, __ATOMIC_ACQUIRE);
}

void void_diag_exit(void);

void void_android_process_exit(void)
{
    void_diag_exit();
    if (!return_to_launcher || !jvm || !activity) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    jmethodID callback = (*env)->GetStaticMethodID(env, (jclass)activity, "onGameExit", "()V");
    if (callback) (*env)->CallStaticVoidMethod(env, (jclass)activity, callback);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[port] Java launcher callback failed");
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

/* The activity's surface comes and goes (Home, the app switcher, the screen
 * turning off): window_serial counts the changes, and the renderer takes a
 * new one up at its next present (d3d9_gl.c), acknowledging the serial it
 * has switched to; a destroyed surface waits (briefly) for that. */
static uint32_t window_serial, window_acked;
static int audio_paused;
static uint64_t audio_pause_state;

uint64_t void_audio_pause_state(void)
{
    return __atomic_load_n(&audio_pause_state, __ATOMIC_ACQUIRE);
}

static void remember_display_size_locked(int w, int h)
{
    if (w > 0 && h > 0) { display_width = w; display_height = h; }
}

/* Each size query of a window is a Binder call, and several places ask in every frame. The renderer
 * measures the window once, at its present, and the size stands until the next one: a resize is seen a
 * frame later at the most. `measured_serial` is the window it was measured in; another window (or no
 * present yet) is asked directly. The file window-size-original with 1: every caller asks, as before. */
static uint32_t measured_serial;               /* 0: none; window_serial starts at 1 */

static int window_size_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "window-size-original", "[window] size query original=%d (cached for this process)");
}

static void measured_locked(uint32_t serial, int w, int h)
{
    measured_serial = window && serial == window_serial && w > 0 && h > 0 ? serial : 0;
    if (measured_serial) remember_display_size_locked(w, h);
}

/* Before Android 12 every question for the size is a call into the compositor's process, two a frame on the game thread
 * (0.3 M cycles there and the work on the other side). The surface reports its changes (nativeSurfaceChanged): the renderers
 * ask for the 30 frames after one, for a window they have not measured yet, and every 64th frame.
 * The file window-size-each-frame with 1 asks in every frame, as before. */
static int window_size_asks;                   /* atomic: the UI thread sets it */
static uint32_t window_size_serial;            /* the renderer's thread only, as the count */
static unsigned window_size_frames;
int void_android_window_size_due(uint32_t serial)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    if (void_native_mode_get(&cache, "window-size-each-frame", "[window] size asked each frame=%d (cached for this process)")) return 1;
    int asks = __atomic_load_n(&window_size_asks, __ATOMIC_RELAXED);
    if (serial != window_size_serial) { window_size_serial = serial; window_size_frames = 0; return 1; }
    if (asks > 0) { __atomic_compare_exchange_n(&window_size_asks, &asks, asks - 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED); window_size_frames = 0; return 1; }
    return ++window_size_frames % 64 == 0;
}
JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeSurfaceChanged(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    __atomic_store_n(&window_size_asks, 30, __ATOMIC_RELEASE);
}

/* The renderer has just measured the window it took with `serial` (h5r_gles.c gl_present). */
void void_android_display_presented(uint32_t serial, int w, int h)
{
    if (window_size_original()) return;
    pthread_mutex_lock(&window_lock);
    measured_locked(serial, w, h);
    pthread_mutex_unlock(&window_lock);
}

/* The same for a renderer whose present does not need the window's size (h5r_device.c). */
void void_android_display_refresh(void)
{
    if (window_size_original()) return;
    pthread_mutex_lock(&window_lock);
    uint32_t serial = window_serial;
    pthread_mutex_unlock(&window_lock);
    if (!void_android_window_size_due(serial)) return;
    pthread_mutex_lock(&window_lock);
    if (window) measured_locked(window_serial, ANativeWindow_getWidth(window), ANativeWindow_getHeight(window));
    pthread_mutex_unlock(&window_lock);
}

/* Physical dimensions are independent of the game's backbuffer/input size. */
int void_android_display_size(int *w, int *h)
{
    pthread_mutex_lock(&window_lock);
    if (window && (!measured_serial || measured_serial != window_serial))
        remember_display_size_locked(ANativeWindow_getWidth(window), ANativeWindow_getHeight(window));
    *w = display_width; *h = display_height;
    int valid = *w > 0 && *h > 0;
    pthread_mutex_unlock(&window_lock);
    return valid;
}

/* Java supplies display DPI; convert physical millimetres into backbuffer coordinates. */
static float touch_dpi_x = 160, touch_dpi_y = 160;
JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeTouchMetrics(JNIEnv *env, jclass type,
        jfloat xdpi, jfloat ydpi)
{
    (void)env; (void)type;
    pthread_mutex_lock(&window_lock);
    if (isfinite(xdpi) && xdpi >= 80 && xdpi <= 1000) touch_dpi_x = xdpi;
    if (isfinite(ydpi) && ydpi >= 80 && ydpi <= 1000) touch_dpi_y = ydpi;
    pthread_mutex_unlock(&window_lock);
}

int void_android_touch_mm(float mm, float *x, float *y)
{
    int bw, bh; void_input_screen_size(&bw, &bh);
    pthread_mutex_lock(&window_lock);
    int pw = display_width, ph = display_height;
    float dx = touch_dpi_x, dy = touch_dpi_y;
    pthread_mutex_unlock(&window_lock);
    if (!isfinite(mm) || mm <= 0 || bw <= 0 || bh <= 0 || pw <= 0 || ph <= 0) return 0;
    *x = mm * dx / 25.4f * (float)bw / (float)pw;
    *y = mm * dy / 25.4f * (float)bh / (float)ph;
    return 1;
}

int void_android_render_ready(void)
{
    pthread_mutex_lock(&window_lock);
    int ready = window != NULL && !(void_audio_pause_state() & 1u);
    pthread_mutex_unlock(&window_lock);
    return ready;
}

/* d3d9_gl.c asks for the window when the game creates its device; wait for
 * the surface if the activity has not delivered it yet. */
void *void_android_window(void)
{
    pthread_mutex_lock(&window_lock);
    while (!window) pthread_cond_wait(&window_cond, &window_lock);
    ANativeWindow *w = window;
    pthread_mutex_unlock(&window_lock);
    return w;
}

/* The current window (NULL while the activity has none) and its serial; with
 * wait set, block until there is one. */
void *void_android_window_current(uint32_t *serial, int wait)
{
    pthread_mutex_lock(&window_lock);
    while (wait && !window) pthread_cond_wait(&window_cond, &window_lock);
    ANativeWindow *w = window;
    *serial = window_serial;
    pthread_mutex_unlock(&window_lock);
    return w;
}

void void_android_window_ack(uint32_t serial)
{
    pthread_mutex_lock(&window_lock);
    window_acked = serial;
    pthread_cond_broadcast(&window_cond);
    pthread_mutex_unlock(&window_lock);
}

/* The DXVK renderer (d3d9_dxvk.c): the current window with a reference of its own, taken
 * before nativeSurface can release it; a device keeps presenting into it across a swap. */
void *void_android_window_acquire(uint32_t *serial)
{
    pthread_mutex_lock(&window_lock);
    ANativeWindow *w = window;
    if (w) ANativeWindow_acquire(w);
    *serial = window_serial;
    pthread_mutex_unlock(&window_lock);
    return w;
}

static void *game_main(void *arg)
{
    (void)arg;
    /* The game's own thread had the Java thread's name: traces and vendor heuristics see it now. */
    pthread_setname_np(pthread_self(), "h5-game");
    int code = void_game_main(game_dir, data_dir, images_dir, 0);
    void_log("[android] game thread finished with %d", code);
    void_process_exit((uint32_t)code, 0);
    return NULL;
}

JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *reserved)
{
    (void)reserved;
    jvm = vm;
    return JNI_VERSION_1_6;
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeStart(JNIEnv *env, jobject self, jstring game,
    jstring data, jstring images, jstring overlay, jstring cache, jint screen_w, jint screen_h, jboolean verbose)
{
    /* A previous activity may have dropped its queued Java update. Keep an
     * in-flight callback's old generation so it cannot consume this resend. */
    __atomic_fetch_add(&firmware_activity_generation, 1, __ATOMIC_RELEASE);
    if (game_started) return;
    const char *g = (*env)->GetStringUTFChars(env, game, NULL);
    const char *d = (*env)->GetStringUTFChars(env, data, NULL);
    const char *i = (*env)->GetStringUTFChars(env, images, NULL);
    const char *o = overlay ? (*env)->GetStringUTFChars(env, overlay, NULL) : NULL;
    const char *c = cache ? (*env)->GetStringUTFChars(env, cache, NULL) : NULL;
    snprintf(game_dir, sizeof game_dir, "%s", g);
    snprintf(data_dir, sizeof data_dir, "%s", d);
    snprintf(images_dir, sizeof images_dir, "%s", i);
    void_files_set_overlay(o);
    void_files_set_cache(c);
    (*env)->ReleaseStringUTFChars(env, game, g);
    (*env)->ReleaseStringUTFChars(env, data, d);
    (*env)->ReleaseStringUTFChars(env, images, i);
    if (o) (*env)->ReleaseStringUTFChars(env, overlay, o);
    if (c) (*env)->ReleaseStringUTFChars(env, cache, c);
    activity = (*env)->NewGlobalRef(env, self);
    void_verbose = verbose ? 1 : 0;
    pthread_mutex_lock(&window_lock);
    if (!display_width && screen_w > 0 && screen_h > 0 && screen_w >= screen_h)
        remember_display_size_locked(screen_w, screen_h);
    pthread_mutex_unlock(&window_lock);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64u << 20);
    game_started = pthread_create(&game_thread, &attr, game_main, NULL) == 0;
    pthread_attr_destroy(&attr);
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeSurface(JNIEnv *env, jobject self, jobject surface)
{
    port_adpf_block(2, surface == NULL);
    (void)self;
    pthread_mutex_lock(&window_lock);
    ANativeWindow *old = window;
    window = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    if (window) remember_display_size_locked(ANativeWindow_getWidth(window), ANativeWindow_getHeight(window));
    uint32_t serial = ++window_serial;
    pthread_cond_broadcast(&window_cond);
    if (!surface && old) {
        /* Android wants the EGL surface gone before surfaceDestroyed returns;
         * the game thread lets it go at its next present. A game busy
         * loading may not present for a while: do not hold the UI thread
         * long (EGL keeps its own reference to the window meanwhile). */
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += 1;
        while (window_acked != serial && pthread_cond_timedwait(&window_cond, &window_lock, &until) == 0) {}
    }
    pthread_mutex_unlock(&window_lock);
    if (old) ANativeWindow_release(old);
}

/* onPause/onResume: the game itself waits in its present while it has no
 * surface; the audio stream pauses with the activity. */
JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativePause(JNIEnv *env, jobject self, jboolean paused)
{
    port_adpf_block(1, paused);
    (void)env; (void)self;
    uint64_t state = void_audio_pause_state(), next;
    /* Keep transitions even when Home and resume both fall between worker ticks. */
    do {
        if ((state & 1u) == (paused ? 1u : 0u)) break;
        next = ((state & ~UINT64_C(1)) + 2u) | (paused ? 1u : 0u);
    } while (!__atomic_compare_exchange_n(&audio_pause_state, &state, next, 0,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    __atomic_store_n(&audio_paused, (int)(void_audio_pause_state() & 1u), __ATOMIC_RELAXED);
}

/* Scan code (DIK) based input from the touch layer. */
static uint32_t dik_to_vk(uint32_t dik)
{
    for (uint32_t vk = 1; vk < 256; ++vk) if (void_vk_to_dik(vk) == dik) return vk;
    return 0;
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeKey(JNIEnv *env, jobject self, jint scan, jboolean down)
{
    (void)env; (void)self;
    uint32_t vk = dik_to_vk((uint32_t)scan);
    if (vk) void_input_key(vk, down);
}

/* A point of the view in [0,1] as game pixels, undoing the present's
 * aspect-preserving fit (d3d9_gl.c). */
static int map_touch_point(float x, float y, float dx, float dy,
                          float *gx, float *gy, float *gdx, float *gdy)
{
    int w, h;
    void_input_screen_size(&w, &h);
    pthread_mutex_lock(&window_lock);
    int present = window != NULL;
    float sw = (float)w, sh = (float)h;
    if (window && measured_serial == window_serial) { sw = (float)display_width; sh = (float)display_height; }
    else if (window) { sw = (float)ANativeWindow_getWidth(window); sh = (float)ANativeWindow_getHeight(window); }
    pthread_mutex_unlock(&window_lock);
    if (w <= 0 || h <= 0 || sw <= 0 || sh <= 0) {
        *gx = *gy = *gdx = *gdy = 0;
        return -1;
    }
    float scale = sw / (float)w < sh / (float)h ? sw / (float)w : sh / (float)h;
    float ox = (sw - (float)w * scale) / 2.0f, oy = (sh - (float)h * scale) / 2.0f;
    *gx = (x * sw - ox) / scale;
    *gy = (y * sh - oy) / scale;
    *gdx = *gx - ((x - dx) * sw - ox) / scale;
    *gdy = *gy - ((y - dy) * sh - oy) / scale;
    if (!present) return -1;
    return x >= 0 && x <= 1 && y >= 0 && y <= 1 &&
           *gx >= 0 && *gx < w && *gy >= 0 && *gy < h;
}

static void view_to_game(float x, float y, int *gx, int *gy)
{
    float px = 0, py = 0, dx, dy;
    map_touch_point(x, y, 0, 0, &px, &py, &dx, &dy);
    *gx = (int)px; *gy = (int)py;
}

static void physical_input_mode(void)
{
    void_touch_event event = {TOUCH_POINTER, 0, 0, 0, 0, 1, 0};
    void_touch_enqueue(&event);
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeHardwareKey(JNIEnv *env, jobject self,
    jint vk, jboolean down)
{
    (void)env; (void)self;
    if (vk <= 0 || vk > 255 || !void_vk_to_dik((uint32_t)vk)) return;
    if (vk == 0xC0) {
        if (down) {
            const void_touch_event event = {.kind = TOUCH_CONSOLE_TOGGLE, .scale = 1};
            void_touch_enqueue(&event);
        }
        return;
    }
    if (down) physical_input_mode();
    void_input_key((uint32_t)vk, down);
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativePointer(JNIEnv *env, jobject self,
    jfloat x, jfloat y, jboolean relative)
{
    (void)env; (void)self;
    if (!isfinite(x) || !isfinite(y) || fabsf(x) > 4 || fabsf(y) > 4) return;
    int w, h; void_input_screen_size(&w, &h);
    float px, py;
    if (relative) {
        px = x * w; py = y * h;
    } else {
        float dx, dy;
        if (map_touch_point(x, y, 0, 0, &px, &py, &dx, &dy) < 0) return;
    }
    const void_touch_event event = {TOUCH_MOUSE_MOVE, px, py, relative ? 1.0f : 0.0f, 0, 1, 0};
    void_touch_enqueue(&event);
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeMouseButton(JNIEnv *env, jobject self,
    jint button, jboolean down)
{
    (void)env; (void)self;
    if (button < 0 || button > 7) return;
    const void_touch_event event = {.kind = TOUCH_MOUSE_BUTTON, .dx = (float)button, .dy = down ? 1.0f : 0.0f, .scale = 1};
    void_touch_enqueue(&event);
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeWheel(JNIEnv *env, jobject self, jint delta)
{
    (void)env; (void)self;
    if (!delta || delta < -12000 || delta > 12000) return;
    const void_touch_event event = {.kind = TOUCH_MOUSE_WHEEL, .dy = (float)delta, .scale = 1};
    void_touch_enqueue(&event);
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativePadCamera(JNIEnv *env, jobject self,
    jfloat rotation, jfloat tilt)
{
    (void)env; (void)self;
    if (!isfinite(rotation) || !isfinite(tilt) || fabsf(rotation) > 1 || fabsf(tilt) > 1) return;
    void_touch_event event = {TOUCH_PAD_CAMERA, 0, 0, 0, tilt, 1, rotation};
    void_touch_enqueue(&event);
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeTouch(JNIEnv *env, jobject self,
    jint kind, jfloat x, jfloat y, jfloat dx, jfloat dy, jfloat scale, jfloat rotation)
{
    (void)env; (void)self;
    static int ignored;
    void_touch_event event = { kind, x, y, dx, dy, scale, rotation };
    if (kind < TOUCH_BEGIN || kind > TOUCH_KIND_LAST || !isfinite(x) || !isfinite(y) ||
        !isfinite(dx) || !isfinite(dy) || !isfinite(scale) || scale <= 0 ||
        !isfinite(rotation) || fabsf(rotation) > 3.141593f) {
        ignored = 1;
        void_touch_enqueue(&event);
        return;
    }
    if (kind == TOUCH_ABORT) {
        ignored = 0;
        void_touch_enqueue(&event);
        return;
    }
    int inside = map_touch_point(x, y, dx, dy, &event.x, &event.y, &event.dx, &event.dy);
    if (kind == TOUCH_BEGIN) ignored = inside <= 0;
    if (ignored) return;
    if (inside < 0 || (!inside && (kind == TOUCH_TAP || kind == TOUCH_DOUBLE_TAP))) {
        event = (void_touch_event){ TOUCH_ABORT, 0, 0, 0, 0, 1, 0 };
        ignored = 1;
    }
    void_touch_enqueue(&event);
}

/* The saved scales seed the port variables before the game registers them
 * (port_settings.c); the profile's values win once it has some. */
void void_port_set_default(int which, float value);

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeUiScale(JNIEnv *env, jobject self, jfloat scale)
{
    (void)env; (void)self;
    void_port_set_default(0, scale);
    void_touch_set_scale(scale);
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeSafeArea(JNIEnv *env, jclass type,
    jint width, jint height, jint left, jint top, jint right, jint bottom)
{
    (void)env; (void)type;
    void_touch_safe_area(width, height, left, top, right, bottom);
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeRenderScale(JNIEnv *env, jobject self, jfloat scale)
{
    (void)env; (void)self;
    void_port_set_default(1, scale);
    void_touch_set_render_scale(scale);
}

void void_port_request_render_scale_restore(void);
JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeRestoreRenderScale(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    void_port_request_render_scale_restore();
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeCameraSensitivity(JNIEnv *env, jobject self, jfloat value)
{
    (void)env; (void)self;
    void_port_set_default(2, value);
}

/* The frame-rate combobox items: the display's refresh rates. */
JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeRefreshRates(JNIEnv *env, jobject self, jfloatArray rates)
{
    (void)self;
    float values[32];
    jsize count = rates ? (*env)->GetArrayLength(env, rates) : 0;
    if (count > 32) count = 32;
    if (count > 0) (*env)->GetFloatArrayRegion(env, rates, 0, count, values);
    void_port_set_refresh_rates(values, (int)count);
}

JNIEXPORT jboolean JNICALL Java_org_homm5_port_GameActivity_nativeText(JNIEnv *env, jobject self,
    jint generation, jstring text)
{
    (void)self;
    if (!text) return JNI_FALSE;
    jsize count = (*env)->GetStringLength(env, text);
    if (count <= 0 || count > 256) return JNI_FALSE;
    const jchar *units = (*env)->GetStringChars(env, text, NULL);
    if (!units) return JNI_FALSE;
    int accepted = void_touch_text_enqueue((uint32_t)generation, units, (uint32_t)count);
    (*env)->ReleaseStringChars(env, text, units);
    return accepted ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_org_homm5_port_GameActivity_nativeTextKey(JNIEnv *env, jobject self,
    jint generation, jint key, jint count)
{
    (void)env; (void)self;
    return void_touch_text_key((uint32_t)generation, (uint32_t)key, (uint32_t)count) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL Java_org_homm5_port_GameActivity_nativeTextCancel(JNIEnv *env, jobject self)
{
    (void)env; (void)self;
    return (jint)void_touch_text_cancel();
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeCheatAction(JNIEnv *env, jclass type,
    jint generation, jint action, jint value)
{
    (void)env; (void)type;
    if (generation < 1 || generation > 0xFFFFFF || action < 0 || action > 9 || value < 0 || value > 1000000) return;
    const void_touch_event event = {.kind = TOUCH_CHEAT_ACTION, .x = (float)action,
        .y = (float)value, .dx = (float)generation, .scale = 1};
    void_touch_enqueue(&event);
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeCombatConfirm(JNIEnv *env, jclass type,
    jint generation)
{
    (void)env; (void)type;
    if (generation < 1 || generation > 0xFFFFFF) return;
    const void_touch_event event = {.kind = TOUCH_COMBAT_CONFIRM, .dx = (float)generation, .scale = 1};
    void_touch_enqueue(&event);
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeArmyAction(JNIEnv *env, jclass type,
    jint generation, jint action)
{
    (void)env;(void)type;
    if (generation<0 || generation>0xFFFFFF || action<0 || action>3 || (!generation && action!=3)) return;
    const void_touch_event event={.kind=TOUCH_ARMY_ACTION,.x=(float)generation,.y=(float)action,.scale=1};
    void_touch_enqueue(&event);
}

void void_android_army_actions(uint32_t generation,float x,float y)
{
    if (!jvm || !activity) return;
    JNIEnv *env=NULL;
    int attached=(*jvm)->GetEnv(jvm,(void **)&env,JNI_VERSION_1_6)==JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm,&env,NULL)!=JNI_OK) return;
    if (!env) return;
    int width,height;void_input_screen_size(&width,&height);
    jmethodID callback=(*env)->GetStaticMethodID(env,(jclass)activity,"onArmyActions","(IFFII)V");
    if (callback) (*env)->CallStaticVoidMethod(env,(jclass)activity,callback,
        (jint)generation,(jfloat)x,(jfloat)y,(jint)width,(jint)height);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[touch] army actions callback failed");
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

/* Copy words only. All engine text/window calls remain on the guest UI thread. */
int void_android_resource_income_label(uint16_t *text, unsigned capacity)
{
    if (!jvm || !activity || capacity < 2) return 0;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return 0;
    if (!env) return 0;
    int count = 0;
    jmethodID callback = (*env)->GetStaticMethodID(env, (jclass)activity, "resourceIncomeLabel", "()Ljava/lang/String;");
    jstring label = callback ? (jstring)(*env)->CallStaticObjectMethod(env, (jclass)activity, callback) : NULL;
    if (label && !(*env)->ExceptionCheck(env)) {
        jsize length = (*env)->GetStringLength(env, label);
        if (length > 0 && (unsigned)length < capacity) {
            (*env)->GetStringRegion(env, label, 0, length, (jchar *)text);
            count = length;
        }
    }
    if (label) (*env)->DeleteLocalRef(env, label);
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); count = 0; }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
    return count;
}

void void_android_resource_panel(const int32_t stock[7], const int32_t income[7])
{
    if (!jvm || !activity) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    jintArray values = (*env)->NewIntArray(env, 14);
    if (values) {
        (*env)->SetIntArrayRegion(env, values, 0, 7, (const jint *)stock);
        (*env)->SetIntArrayRegion(env, values, 7, 7, (const jint *)income);
        jmethodID callback = (*env)->GetStaticMethodID(env, (jclass)activity, "onResourcePanel", "([I)V");
        if (callback) (*env)->CallStaticVoidMethod(env, (jclass)activity, callback, values);
        (*env)->DeleteLocalRef(env, values);
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[touch] resource panel callback failed");
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

void void_android_combat_overlay(uint32_t generation, uint32_t hint_epoch, int hint,
    const float *route, unsigned count)
{
    d3d_gl_combat_route(route, count);
    h5r_combat_route(route, count);
    static uint32_t sent_generation = UINT32_MAX, sent_epoch;
    static int sent_hint;
    if (sent_generation == generation && sent_epoch == hint_epoch && sent_hint == hint) return;
    if (!jvm || !activity) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    jmethodID callback = (*env)->GetStaticMethodID(env, (jclass)activity, "onCombatOverlay", "(III)V");
    if (callback && !(*env)->ExceptionCheck(env)) {
        (*env)->CallStaticVoidMethod(env, (jclass)activity, callback, (jint)generation, (jint)hint_epoch, (jint)hint);
        if (!(*env)->ExceptionCheck(env)) {
            sent_generation = generation; sent_epoch = hint_epoch; sent_hint = hint;
        }
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[touch] combat overlay callback failed");
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

void void_android_cheats(uint32_t generation, int state)
{
    if (!jvm || !activity) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    jmethodID callback = (*env)->GetStaticMethodID(env, (jclass)activity, "onCheats", "(II)V");
    if (callback) (*env)->CallStaticVoidMethod(env, (jclass)activity, callback, (jint)generation, (jint)state);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[cheats] Java callback failed");
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

void void_android_split_zones(int zone, int progress)
{
    if (!jvm || !activity) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    int width, height; void_input_screen_size(&width, &height);
    jmethodID callback = (*env)->GetStaticMethodID(env, (jclass)activity, "onTroopZones", "(IIII)V");
    if (callback) (*env)->CallStaticVoidMethod(env, (jclass)activity, callback,
        (jint)zone, (jint)progress, (jint)width, (jint)height);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[touch] troop zone callback failed");
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

void void_android_split_hint(int visible)
{
    if (!jvm || !activity) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    int width, height; void_input_screen_size(&width, &height);
    jmethodID callback = (*env)->GetStaticMethodID(env, (jclass)activity, "onTroopHint", "(ZII)V");
    if (callback) (*env)->CallStaticVoidMethod(env, (jclass)activity, callback,
        (jboolean)visible, (jint)width, (jint)height);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[touch] troop hint callback failed");
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

void void_android_touch_hint(int id)
{
    if (!jvm || !activity) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    jmethodID callback = (*env)->GetStaticMethodID(env, (jclass)activity, "showTouchHint", "(I)V");
    if (callback) (*env)->CallStaticVoidMethod(env, (jclass)activity, callback, (jint)id);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[touch] hint callback failed");
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

void void_android_text_focus(int enabled, uint32_t generation)
{
    if (!jvm || !activity) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    jmethodID callback = (*env)->GetStaticMethodID(env, (jclass)activity, "onTextFocus", "(ZI)V");
    if (callback) (*env)->CallStaticVoidMethod(env, (jclass)activity, callback, enabled ? JNI_TRUE : JNI_FALSE, (jint)generation);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[ime] Java focus callback failed");
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

void void_android_text_state(uint32_t generation, const uint16_t *text, uint32_t count, uint32_t caret)
{
    if (!jvm || !activity || count > 4096 || caret > count || (!text && count)) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    static const jchar empty;
    jstring value = (*env)->NewString(env, text ? (const jchar *)text : &empty, (jsize)count);
    if (value) {
        jmethodID callback = (*env)->GetStaticMethodID(env, (jclass)activity,
            "onTextState", "(ILjava/lang/String;I)V");
        if (callback) (*env)->CallStaticVoidMethod(env, (jclass)activity, callback,
            (jint)generation, value, (jint)caret);
        (*env)->DeleteLocalRef(env, value);
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[ime] Java text callback failed");
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

/* The loading screen polls the startup: files opened so far, and readiness. */
static int load_ready, menu_ready;

void void_android_load_ready(void) { __atomic_store_n(&load_ready, 1, __ATOMIC_RELEASE); }

JNIEXPORT jint JNICALL Java_org_homm5_port_GameActivity_nativeLoadWork(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    return (jint)(void_perf_calls(VOID_PERF_FILE_OPEN) + void_perf_calls(VOID_PERF_FILE_MAP));
}

JNIEXPORT jboolean JNICALL Java_org_homm5_port_GameActivity_nativeLoadReady(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    return __atomic_load_n(&load_ready, __ATOMIC_ACQUIRE) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeMenuReady(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    __atomic_store_n(&menu_ready, 1, __ATOMIC_RELEASE);
}

int void_android_menu_ready(void) { return __atomic_load_n(&menu_ready, __ATOMIC_ACQUIRE); }

/* port_settings.c: a profile or the options page changed a port variable;
 * Java keeps it as the next start's default. */
void void_android_settings_changed(int which, float value)
{
    if (!jvm || !activity) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    jmethodID callback = (*env)->GetStaticMethodID(env, (jclass)activity, "onPortSetting", "(IF)V");
    if (callback) (*env)->CallStaticVoidMethod(env, (jclass)activity, callback, (jint)which, (jfloat)value);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[port] Java settings callback failed");
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

/* Developer settings keep UI/display effects without saving startup seeds. */
void void_android_settings_preview(int which, float value)
{
    if (!jvm || !activity) return;
    JNIEnv *env = NULL;
    int attached = (*jvm)->GetEnv(jvm, (void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED;
    if (attached && (*jvm)->AttachCurrentThread(jvm, &env, NULL) != JNI_OK) return;
    if (!env) return;
    jmethodID callback = (*env)->GetStaticMethodID(env, (jclass)activity, "onPortSettingPreview", "(IF)V");
    if (callback) (*env)->CallStaticVoidMethod(env, (jclass)activity, callback, (jint)which, (jfloat)value);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        void_log("[port] Java settings callback failed");
    }
    if (attached) (*jvm)->DetachCurrentThread(jvm);
}

/* ------------------------------------------------------------- audio */
static AAudioStream *stream;
static pthread_mutex_t audio_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t stream_pause_state;
static uint64_t audio_short_writes, audio_dropped_frames, audio_errors;
static unsigned audio_zero_chunks;
static int32_t audio_last_xruns;
static unsigned audio_bad_chunks;
/* Keep the server-mixed route that survives the tested MMAP stalls; tune its
 * active queue too, rather than inheriting the device's maximum buffer. */
static int audio_normal_output = 1;
/* A changed output route (a headset or Bluetooth device, the system capturing
 * the output) or a restarted audio server disconnects the stream: a write or an
 * open fails. The next chunk reopens; an open that fails, or a stream that fails
 * within a second of opening, retries 20 ms, 40 ms, ... up to 2 s later, while
 * the mixer keeps pacing the game's buffers. Losses and returns are logged, at
 * most 8 lines per 10 s. */
#define AUDIO_RETRY_FIRST_NS 20000000LL
#define AUDIO_RETRY_MAX_NS 2000000000LL
static int64_t audio_retry_at, audio_retry_delay, audio_stream_opened, audio_lost_at, audio_log_window;
static unsigned audio_lost_attempts, audio_log_count;
static uint64_t audio_lost_frames, audio_reconnects;
/* The unwritten tail of a chunk whose write failed starts the next stream of
 * the same foreground epoch: a disconnect drops no PCM the mixer produced. */
#define AUDIO_PENDING_FRAMES 480u
static int16_t audio_pending[2 * AUDIO_PENDING_FRAMES];
static uint32_t audio_pending_frames;
static uint64_t audio_pending_state;
/* Debug: <userdata>/audio_fault, read at most once a second, holds "disconnect [n]"
 * (the next n writes fail with AAUDIO_ERROR_DISCONNECTED) or "unavailable [n]"
 * (the next n opens fail with AAUDIO_ERROR_UNAVAILABLE). The file is removed;
 * where it cannot be, the same text does not apply again. */
static unsigned audio_fault_writes, audio_fault_opens;
static int64_t audio_fault_polled;
static char audio_fault_last[64];

static int64_t audio_now(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec;
}

static int audio_may_log(int64_t now)
{
    if (!audio_log_window || now - audio_log_window >= 10000000000LL) {
        if (audio_log_count > 8) void_log("[audio] %u more loss/return lines suppressed", audio_log_count - 8);
        audio_log_window = now;
        audio_log_count = 0;
    }
    return ++audio_log_count <= 8;
}

static void audio_fault_poll(int64_t now)
{
    if (audio_fault_polled && now - audio_fault_polled < 1000000000LL) return;
    audio_fault_polled = now;
    char path[1200], line[64] = "", kind[16] = "";
    snprintf(path, sizeof path, "%s/audio_fault", void_data_dir());
    FILE *file = fopen(path, "r");
    if (!file) return;
    if (!fgets(line, sizeof line, file)) line[0] = 0;
    fclose(file);
    if (unlink(path)) {
        if (!strcmp(line, audio_fault_last)) return;
        snprintf(audio_fault_last, sizeof audio_fault_last, "%s", line);
    }
    unsigned count = 1;
    if (sscanf(line, "%15s %u", kind, &count) < 1) return;
    if (count > 1000) count = 1000;
    if (!strcmp(kind, "disconnect")) audio_fault_writes = count;
    else if (!strcmp(kind, "unavailable")) audio_fault_opens = count;
    else { void_log("[audio] fault injection: unknown request '%s'", kind); return; }
    void_log("[audio] fault injection: %s x%u", kind, count);
}

static void audio_close_stream(void)
{
    if (stream) {
        AAudioStream_requestStop(stream);
        AAudioStream_close(stream);
    }
    stream = NULL;
    audio_zero_chunks = 0;
    audio_last_xruns = 0;
    audio_bad_chunks = 0;
}

static void audio_mark_lost(int64_t now)
{
    if (audio_lost_at) return;
    audio_lost_at = now;
    audio_lost_attempts = 0;
    audio_lost_frames = 0;
}

/* An open, prime or start failed: the output is unavailable for now. */
static void audio_open_failed(aaudio_result_t error)
{
    int64_t now = audio_now();
    ++audio_errors;
    audio_mark_lost(now);
    ++audio_lost_attempts;
    audio_retry_delay = !audio_retry_delay ? AUDIO_RETRY_FIRST_NS :
        audio_retry_delay < AUDIO_RETRY_MAX_NS / 2 ? audio_retry_delay * 2 : AUDIO_RETRY_MAX_NS;
    audio_retry_at = now + audio_retry_delay;
    if (audio_may_log(now))
        void_log("[audio] output unavailable: error %d (%s); next attempt in %lld ms", (int)error,
                 AAudio_convertResultToText(error), (long long)(audio_retry_delay / 1000000));
    audio_close_stream();
}

/* A running stream failed (a write: the route changed): reopen at the next chunk. */
static void audio_close_failed(aaudio_result_t error)
{
    int64_t now = audio_now();
    if (stream && audio_stream_opened && now - audio_stream_opened < 1000000000LL) {
        audio_open_failed(error);
        return;
    }
    ++audio_errors;
    audio_mark_lost(now);
    audio_retry_at = 0;
    audio_retry_delay = 0;
    if (audio_may_log(now))
        void_log("[audio] stream error %d (%s); reopening on next chunk", (int)error, AAudio_convertResultToText(error));
    audio_close_stream();
}

/* A timed-out write can accept a prefix. Never resend it or silently discard
 * the suffix; retry within a bounded budget, with no guest VM lock held. After
 * a failed write the suffix waits for the next stream (audio_pending). */
static uint32_t audio_write_frames(const int16_t *frames, uint32_t count)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t deadline = (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec + 100000000LL;
    uint32_t written = 0;
    uint64_t pause = stream_pause_state;
    int failed = 0;
    while (written < count && void_audio_pause_state() == pause) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t remaining = deadline - ((int64_t)now.tv_sec * 1000000000LL + now.tv_nsec);
        if (remaining <= 0) break;
        aaudio_result_t result;
        if (audio_fault_writes) {
            --audio_fault_writes;
            result = AAUDIO_ERROR_DISCONNECTED;
            void_log("[audio] fault injection: write fails with %d", (int)result);
        } else {
            result = AAudioStream_write(stream, frames + written * 2,
                (int32_t)(count - written), remaining < 20000000LL ? remaining : 20000000LL);
        }
        if (result < 0) { audio_close_failed(result); failed = 1; break; }
        if ((uint32_t)result < count - written) ++audio_short_writes;
        written += (uint32_t)result;
        if (!result) usleep(1000);
    }
    if (written < count && void_audio_pause_state() == pause) {
        uint32_t left = count - written;
        if (failed && !audio_retry_at) {   /* kept only for an immediate reopen */
            uint32_t keep = left < AUDIO_PENDING_FRAMES ? left : AUDIO_PENDING_FRAMES;
            memmove(audio_pending, frames + (size_t)written * 2, (size_t)keep * 2 * sizeof *frames);
            audio_pending_frames = keep;
            audio_pending_state = pause;
            left -= keep;
        }
        if (left) {
            if (audio_dropped_frames < 1920)
                void_log("[audio] discarded %u unwritten frames after timeout/error", left);
            audio_dropped_frames += left;
            if (failed) audio_lost_frames += left;
        }
    }
    return written;
}

uint32_t void_audio_output(const int16_t *frames, uint32_t count)
{
    pthread_mutex_lock(&audio_lock);
    uint64_t pause = void_audio_pause_state();
    /* Pause retains queued PCM; a fresh foreground epoch needs a fresh stream. */
    if (stream && pause != stream_pause_state) audio_close_stream();
    if (audio_pending_frames && pause != audio_pending_state) audio_pending_frames = 0;
    if (pause & 1u) {
        /* mixer_main already paces every chunk, including in the background;
           the next foreground epoch opens on whatever route is current. */
        audio_retry_at = 0;
        audio_retry_delay = 0;
        audio_lost_at = 0;
        pthread_mutex_unlock(&audio_lock);
        return 0;
    }
    int64_t now = audio_now();
    audio_fault_poll(now);
    if (!stream && audio_retry_at && now < audio_retry_at) {
        /* The output is gone: the mixer's clock keeps the game's buffers moving. */
        audio_dropped_frames += count + audio_pending_frames;
        audio_lost_frames += count + audio_pending_frames;
        audio_pending_frames = 0;
        pthread_mutex_unlock(&audio_lock);
        return 0;
    }
    if (!stream) {
        AAudioStreamBuilder *b = NULL;
        aaudio_result_t created = AAUDIO_ERROR_UNAVAILABLE;
        if (audio_fault_opens) {
            --audio_fault_opens;
            void_log("[audio] fault injection: open fails with %d", (int)created);
        } else created = AAudio_createStreamBuilder(&b);
        if (created == AAUDIO_OK) {
            AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
            AAudioStreamBuilder_setChannelCount(b, 2);
            AAudioStreamBuilder_setSampleRate(b, 48000);
            AAudioStreamBuilder_setBufferCapacityInFrames(b, 1920);
            AAudioStreamBuilder_setPerformanceMode(b, audio_normal_output ?
                AAUDIO_PERFORMANCE_MODE_NONE : AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
            void_native_worker_affinity_begin();
            aaudio_result_t result = AAudioStreamBuilder_openStream(b, &stream);
            void_native_worker_affinity_end();
            if (result == AAUDIO_OK) {
                stream_pause_state = pause;
                /* The producer wakes every 10 ms; two tiny MMAP bursts cannot cover it. */
                int32_t burst = AAudioStream_getFramesPerBurst(stream);
                int32_t target = burst > 0 ? (int32_t)(((int64_t)960 + burst - 1) / burst * burst) : 960;
                int32_t before = AAudioStream_getBufferSizeInFrames(stream);
                if (before != target) AAudioStream_setBufferSizeInFrames(stream, target);
                void_log("[audio] output: burst %d, capacity %d, buffer %d -> %d frames, normal %d", (int)burst,
                    (int)AAudioStream_getBufferCapacityInFrames(stream), (int)before,
                    (int)AAudioStream_getBufferSizeInFrames(stream), audio_normal_output);
                /* MMAP can erase pre-start PCM: prime silence, then send the whole chunk. */
                static const int16_t silence[2 * 480] = {0};
                result = AAudioStream_write(stream, silence, (int32_t)(count < 480 ? count : 480), 0);
                if (result >= 0) {
                    if (void_audio_pause_state() == pause) {
                        void_native_worker_affinity_begin();
                        result = AAudioStream_requestStart(stream);
                        void_native_worker_affinity_end();
                    }
                    else audio_close_stream();
                }
                if (result < 0) audio_open_failed(result);
            } else { stream = NULL; audio_open_failed(result); }
            AAudioStreamBuilder_delete(b);
        } else audio_open_failed(created);
        if (!stream) {
            if (void_audio_pause_state() == pause) {
                audio_dropped_frames += count + audio_pending_frames;
                if (audio_lost_at) audio_lost_frames += count + audio_pending_frames;
            }
            audio_pending_frames = 0;
            pthread_mutex_unlock(&audio_lock);
            return 0;
        }
        audio_stream_opened = audio_now();
        audio_retry_at = 0;
        if (audio_lost_at) {
            ++audio_reconnects;
            if (audio_may_log(audio_stream_opened))
                void_log("[audio] output back after %lld ms: %u failed opens, %llu frames not played",
                         (long long)((audio_stream_opened - audio_lost_at) / 1000000), audio_lost_attempts,
                         (unsigned long long)audio_lost_frames);
            audio_lost_at = 0;
        }
    }
    if (audio_pending_frames) {
        /* The tail of the chunk that hit the disconnect plays first. */
        uint32_t pending = audio_pending_frames;
        audio_pending_frames = 0;
        audio_write_frames(audio_pending, pending);
    }
    uint32_t written = 0;
    if (stream) written = audio_write_frames(frames, count);
    else if (void_audio_pause_state() == pause) {
        audio_dropped_frames += count;
        audio_lost_frames += count;
    }
    if (written || void_audio_pause_state() != pause) audio_zero_chunks = 0;
    else if (stream && count && !audio_normal_output && ++audio_zero_chunks == 3) {
        audio_normal_output = 1;
        ++audio_errors;
        void_log("[audio] low latency stream stalled for 3 chunks; using normal output until process exit");
        audio_close_stream();
    }
    if (stream) {
        int32_t xruns = AAudioStream_getXRunCount(stream);
        if (xruns > audio_last_xruns) {
            int32_t size = AAudioStream_getBufferSizeInFrames(stream);
            int32_t capacity = AAudioStream_getBufferCapacityInFrames(stream);
            int32_t burst = AAudioStream_getFramesPerBurst(stream);
            int32_t grown = size;
            if (size > 0 && capacity > size) {
                int64_t target = (int64_t)size + (burst > 480 ? burst : 480);
                if (burst > 0) target = (target + burst - 1) / burst * burst;
                grown = AAudioStream_setBufferSizeInFrames(stream, (int32_t)(target < capacity ? target : capacity));
            }
            if (grown > size) {
                audio_bad_chunks = 0;
                void_log("[audio] underruns %d: buffer %d -> %d frames", (int)xruns, (int)size, (int)grown);
            } else if (!audio_normal_output && ++audio_bad_chunks == 3) {
                audio_normal_output = 1;
                ++audio_errors;
                void_log("[audio] low latency underruns persist at buffer limit; using normal output until process exit");
                audio_close_stream();
            }
        } else audio_bad_chunks = 0;
        if (stream && xruns >= 0) audio_last_xruns = xruns;
    }
    /* Level of what reached the device, every 10 s of audio: silence or
     * underruns show up in the log rather than only by ear. */
    static uint32_t level_frames;
    static double level_sum;
    static int level_peak;
    for (uint32_t i = 0; i < written * 2; ++i) {
        int v = frames[i] < 0 ? -frames[i] : frames[i];
        if (v > level_peak) level_peak = v;
        level_sum += (double)frames[i] * frames[i];
    }
    level_frames += written;
    if (level_frames >= 48000u * 10u) {
        void_log("[audio] last 10 s: peak %d, rms %.0f, underruns %d, short writes %llu, dropped frames %llu, errors %llu, reconnects %llu",
                 level_peak, sqrt(level_sum / (2.0 * level_frames)), stream ? (int)AAudioStream_getXRunCount(stream) : -1,
                 (unsigned long long)audio_short_writes, (unsigned long long)audio_dropped_frames,
                 (unsigned long long)audio_errors, (unsigned long long)audio_reconnects);
        level_frames = 0;
        level_sum = 0;
        level_peak = 0;
    }
    /* The mixer only paces chunks, so a queue drained by a late wake or an
     * underrun (MMAP restarts writing at the read position) never refills
     * by itself and every later hiccup underruns: ask for the shortfall. */
    uint32_t wanted = 0;
    if (stream && written == count && void_audio_pause_state() == pause) {
        int64_t queued = AAudioStream_getFramesWritten(stream) - AAudioStream_getFramesRead(stream);
        int32_t size = AAudioStream_getBufferSizeInFrames(stream);
        /* Bluetooth can expose >400 ms: mixing that far ahead overtakes FMOD's 186 ms ring. */
        if (audio_normal_output && size > 1920) size = 1920;
        if (queued >= 0 && size > 0 && queued < size) wanted = (uint32_t)(size - queued);
    }
    pthread_mutex_unlock(&audio_lock);
    return wanted;
}
#endif
