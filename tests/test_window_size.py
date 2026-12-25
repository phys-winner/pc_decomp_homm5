"""The window's size is asked at the renderer's present, for 30 frames after a change and every 64th frame, and follows a
change the surface reports by the next frame."""
import re
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#pragma warning(disable:4100 4189 4505 4127)
typedef struct { int w, h, references; } ANativeWindow;
typedef int pthread_mutex_t; typedef int pthread_cond_t; typedef int void_native_mode_cache;
struct when { long long tv_sec; long tv_nsec; };
#define timespec when
#define CLOCK_REALTIME 0
#define VOID_NATIVE_MODE_CACHE_INIT (-1)
#define JNIEXPORT
#define JNICALL
typedef void JNIEnv; typedef void *jobject; typedef void *jclass;
#define __ATOMIC_RELAXED 0                                   /* one thread here */
#define __ATOMIC_ACQ_REL 0
#define __ATOMIC_RELEASE 0
#define __atomic_load_n(p, order) (*(p))
#define __atomic_store_n(p, v, order) (*(p) = (v))
#define __atomic_compare_exchange_n(p, e, v, weak, a, b) (*(p) == *(e) ? (*(p) = (v), 1) : (*(e) = *(p), 0))
static int locked, original, mode_reads, logs; static unsigned queries;
static int pthread_mutex_lock(pthread_mutex_t *m) { (void)m; assert(!locked); locked = 1; return 0; }
static int pthread_mutex_unlock(pthread_mutex_t *m) { (void)m; assert(locked); locked = 0; return 0; }
static int pthread_cond_broadcast(pthread_cond_t *c) { (void)c; assert(locked); return 0; }
static int pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct when *t) { return 1; }
static int clock_gettime(int c, struct when *t) { t->tv_sec = 0; t->tv_nsec = 0; return 0; }
static void port_adpf_block(int kind, int blocked) {}
static int ANativeWindow_getWidth(ANativeWindow *w) { ++queries; return w->w; }
static int ANativeWindow_getHeight(ANativeWindow *w) { ++queries; return w->h; }
static ANativeWindow *ANativeWindow_fromSurface(JNIEnv *env, jobject s) { ANativeWindow *w = (ANativeWindow *)s; ++w->references; return w; }
static void ANativeWindow_release(ANativeWindow *w) { --w->references; }
static int void_native_mode_get(void_native_mode_cache *cache, const char *file, const char *format)
{
    int each = !strcmp(file, "window-size-each-frame");
    assert(!locked && (each || !strcmp(file, "window-size-original")) && strstr(format, "=%d"));    /* no file is read under the lock */
    if (*cache < 0) { *cache = each ? EACH : original; ++mode_reads; ++logs; }
    return *cache;
}
static ANativeWindow *window; static pthread_mutex_t window_lock; static pthread_cond_t window_cond;
static int display_width, display_height; static uint32_t window_serial, window_acked, measured_serial;
#include "window.h"

static uint64_t state = 88172645463325252ull;
static uint32_t rnd(uint32_t n) { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return (uint32_t)((state >> 11) % n); }
static void surface(ANativeWindow *w) { Java_org_homm5_port_GameActivity_nativeSurface(NULL, NULL, w); }
static void resized(void) { Java_org_homm5_port_GameActivity_nativeSurfaceChanged(NULL, NULL); }
static void ask(int w, int h) { int a = -1, b = -1; assert(void_android_display_size(&a, &b)); if (a != w || b != h) { printf("FAIL size %dx%d, wanted %dx%d\n", a, b, w, h); _exit(1); } }
/* what the two renderers do in a present: OpenGL ES with the window it holds, the other through refresh */
static void present(int gles, ANativeWindow *held, uint32_t serial)
{
    static int w, h;
    if (gles) { if (void_android_window_size_due(serial) || w <= 0 || h <= 0) { w = ANativeWindow_getWidth(held); h = ANativeWindow_getHeight(held); void_android_display_presented(serial, w, h); } }
    else void_android_display_refresh();
}
int main(int argc, char **argv)
{
    static ANativeWindow a = {2400, 1080}, b = {1080, 2400}; int w, h;
    original = ORIGINAL;
    assert(!void_android_display_size(&w, &h));            /* nothing known yet */
    surface(&a); ask(2400, 1080); ask(2400, 1080);          /* before the first present every caller asks */
    unsigned before = queries; ask(2400, 1080); assert(queries == before + 2);
    for (int gles = 0; gles < 2; ++gles) {
        surface(&a); a.w = 2400; a.h = 1080; present(gles, &a, window_serial);
        before = queries; for (int i = 0; i < 100; ++i) ask(2400, 1080);
        assert(queries == before + (ORIGINAL ? 200u : 0u));
        a.w = 1600; a.h = 1080; resized();                  /* multi-window: resized without a new surface */
        if (ORIGINAL) ask(1600, 1080);
        present(gles, &a, window_serial); ask(1600, 1080);
        uint32_t old = window_serial; surface(NULL); ask(1600, 1080);       /* hidden: the last size stands */
        present(gles, &a, old); ask(1600, 1080);            /* the renderer lets the old window go only later */
        b.w = 1080; b.h = 2400; surface(&b); ask(1080, 2400);               /* another window: seen at once */
        b.w = 1000; ask(1000, 2400);                        /* ... and asked until it has been presented */
        a.w = 5; present(gles, gles ? &a : &b, gles ? old : window_serial); /* a late present into the old window */
        if (display_width == 5) { printf("FAIL the old window's size\n"); return 1; }          /* void_android_touch_mm reads it */
        if (gles) { b.w = 900; ask(900, 2400); b.w = 1000; }
        present(gles, &b, window_serial); ask(1000, 2400);
        resized(); b.w = -19; present(gles, &b, window_serial); ask(1000, 2400);       /* the window's query failed: keep the last size, */
        b.w = 1000; b.h = 700; ask(1000, 700);              /* and ask again */
        a.w = 2400;
    }
    a.w = 2400; a.h = 1080; surface(&a); for (int i = 0; i < 200; ++i) present(1, &a, window_serial);
    before = queries; for (int i = 0; i < 640; ++i) present(i & 1, &a, window_serial);
    if (queries - before != (EACH || ORIGINAL ? (ORIGINAL && !EACH ? 10u : 1280u) : 20u)) { printf("FAIL %u queries in 640 quiet frames\n", queries - before); return 1; }
    a.w = 1700; for (int i = 0; i < 64; ++i) present(1, &a, window_serial);                                     /* a change nobody reported */
    ask(1700, 1080);
    /* Random frames: every answer is the size now or at the last present, and at most one pair of queries a frame. */
    ANativeWindow pool[4] = {{2400, 1080}, {2340, 1080}, {1280, 720}, {800, 1280}}; ANativeWindow *now = &pool[0], *held = now;
    surface(now); uint32_t held_serial = window_serial; int seen_w = now->w, seen_h = now->h; unsigned frames = 0, changes = 0;
    present(1, held, held_serial);
    for (unsigned step = 0; step < 200000; ++step) {
        uint32_t r = rnd(100);
        if (r < 3) { now->w = 200 + (int)rnd(3000); now->h = 200 + (int)rnd(3000); resized(); ++changes; }
        else if (r < 4) { surface(NULL); now = &pool[rnd(4)]; surface(now); seen_w = now->w; seen_h = now->h; ++changes; }
        before = queries; int fresh = measured_serial == window_serial && !ORIGINAL;
        for (uint32_t i = rnd(6); i; --i) {
            assert(void_android_display_size(&w, &h));
            int current = w == now->w && h == now->h, last = w == seen_w && h == seen_h;
            if (!(ORIGINAL ? current : current || last)) { printf("FAIL a size from two frames ago\n"); return 1; }
        }
        if (fresh && queries != before) { printf("FAIL asked twice in a frame\n"); return 1; }
        if (r < 97) {                                       /* a present; sometimes a frame has none */
            if (held_serial != window_serial) { held = now; held_serial = window_serial; }                /* follow_window */
            int gles = (int)rnd(2); present(gles, held, held_serial); seen_w = now->w; seen_h = now->h; ++frames;
            assert(void_android_display_size(&w, &h) && w == now->w && h == now->h);
        }
    }
    assert(mode_reads == 2 && logs == 2 && !locked);
    printf("PASS window size, original=%d: %u frames, %u changes, %u queries\n", ORIGINAL, frames, changes, queries);
    return 0;
}
'''

NAMES = ('static void remember_display_size_locked(', 'static int window_size_original(', 'static void measured_locked(',
         'void void_android_display_presented(', 'void void_android_display_refresh(', 'int void_android_display_size(',
         'JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeSurface(', 'int void_android_window_size_due(',
         'JNIEXPORT void JNICALL Java_org_homm5_port_GameActivity_nativeSurfaceChanged(')


def text(name):
    return (ROOT / name).read_text(encoding='utf8').replace('\r\n', '\n')


class WindowSizeTest(unittest.TestCase):
    def play(self, name, original=0, change=None, each=0):
        source = text('android/host/android_main.c')
        state = source[source.index('static int window_size_asks;'):source.index('int void_android_window_size_due(')]
        code = 'int void_android_window_size_due(uint32_t serial);\n' + state + '\n'.join(function(source, n) for n in NAMES)
        if change:
            self.assertEqual(code.count(change[0]), 1, change)
            code = code.replace(*change)
        compile_probe('window_size' + name, '#include <stdlib.h>\n' + HARNESS.replace('ORIGINAL', str(original)).replace('EACH', str(each)),
                      {'window.h': code}, extra_flags=('/O2',))

    def rejected(self, name, change):
        with self.assertRaises(AssertionError) as caught:
            self.play('_' + name, change=change)
        self.assertNotIn('error C', str(caught.exception))

    def test_once_a_frame(self):
        self.play('')

    def test_marker_each_frame(self):
        self.play('_each', each=1)

    def test_reject_a_change_not_followed(self):
        self.rejected('change', ('__atomic_store_n(&window_size_asks, 30, __ATOMIC_RELEASE);', ''))

    def test_marker_asks_every_time(self):
        self.play('_original', original=1)

    def test_reject_stale_after_a_new_surface(self):
        self.rejected('serial', ('!measured_serial || measured_serial != window_serial', '!measured_serial'))

    def test_reject_size_of_the_old_window(self):
        self.rejected('old', ('window && serial == window_serial && w > 0', 'window && w > 0'))

    def test_reject_failed_query_kept(self):
        self.rejected('failed', ('serial == window_serial && w > 0 && h > 0 ? serial : 0;', 'serial == window_serial ? serial : 0;'))

    def test_reject_size_never_measured_again(self):
        self.rejected('stuck', ('if (measured_serial) remember_display_size_locked(w, h);', '(void)w; (void)h;'))

    def test_renderers_measure_in_their_present(self):
        present = function(text('android/render/h5r_gles.c'), 'static void gl_present(')
        measured = ('        window_w = ANativeWindow_getWidth(G.window); window_h = ANativeWindow_getHeight(G.window);\n'
                    '        if (void_android_display_presented) void_android_display_presented(G.window_serial, window_w, window_h);')
        self.assertEqual(present.count(measured), 1)
        self.assertLess(present.index('follow_window();'), present.index(measured))
        device = function(text('android/render/h5r_device.c'), 'uint32_t h5r_device_present(')
        self.assertRegex(device, r'if \(d->be == &h5r_vulkan_backend && void_android_display_refresh\) '
                                 r'void_android_display_refresh\(\);\n    d->be->present\(d\);')
        # Touch events map their point with the size of the last present, or ask the window itself when it was not measured yet.
        point = function(text('android/host/android_main.c'), 'static int map_touch_point(')
        self.assertIn('if (window && measured_serial == window_serial) { sw = (float)display_width; sh = (float)display_height; }\n    else if (window) {', point)
        self.assertEqual(len(re.findall('ANativeWindow_getWidth', point)), 1)


if __name__ == '__main__':
    unittest.main()
