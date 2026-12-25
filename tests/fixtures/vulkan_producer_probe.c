/* Real guest-style threads share one machine lock and drive the production entry points of
 * h5r_vulkan.c. Every mocked backend operation waits once with the machine released. */
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t machine = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local int machine_owned;
static int void_machine_is_owned(void) { return machine_owned; }
static void void_blocking_begin(void) { assert(machine_owned); machine_owned = 0; pthread_mutex_unlock(&machine); }
static void void_blocking_end(void) { assert(!machine_owned); pthread_mutex_lock(&machine); machine_owned = 1; }
static void guest_enter(void) { pthread_mutex_lock(&machine); machine_owned = 1; }
static void guest_leave(void) { machine_owned = 0; pthread_mutex_unlock(&machine); }
/* SUPPORT */

typedef struct { int unused; } h5r_device;
typedef struct { int unused; } h5r_image;
typedef struct { int unused; } h5r_buffer;
typedef struct { int unused; } h5r_query;
typedef struct { int unused; } h5r_target;
typedef struct { int unused; } h5r_draw;
static pthread_t caller;
static int expect_fatal;
__attribute__((noreturn)) static void h5r_renderer_failed(int lost, const char *reason)
{
    assert(expect_fatal && lost && !strcmp(reason, "mock device lost"));
    assert(pthread_equal(pthread_self(), caller) && vk_producer_depth == 1);
    puts("PASS device loss reported by the calling thread"); fflush(stdout);
    _Exit(77);
}

/* the window handover */
#define LOGVK(...) ((void)0)
typedef struct { atomic_int refs; uint32_t w, h; } ANativeWindow;
typedef int VkResult;
#define VK_SUCCESS 0
#define VK_NULL_HANDLE 0
#define VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR 1
typedef struct { int sType; const void *pNext; int flags; ANativeWindow *window; } VkAndroidSurfaceCreateInfoKHR;
static struct { int dev, instance, swapchain, surface; ANativeWindow *window; uint32_t window_serial, win_w, win_h; } V;
static atomic_int pace_restart;
static ANativeWindow windows[2];
static _Atomic(ANativeWindow *) window_current;
static atomic_uint window_generation, acknowledged;
static void *void_android_window_current(uint32_t *serial, int wait)
{
    (void)wait; *serial = atomic_load(&window_generation); return atomic_load(&window_current);
}
static void *void_android_window_acquire(uint32_t *serial)
{
    *serial = atomic_load(&window_generation);
    ANativeWindow *w = atomic_load(&window_current);
    if (w) atomic_fetch_add(&w->refs, 1);
    return w;
}
static void void_android_window_ack(uint32_t serial)
{
    if (!atomic_load(&window_current)) assert(!atomic_load(&windows[0].refs) && !atomic_load(&windows[1].refs));
    atomic_store(&acknowledged, serial);
}
static int ANativeWindow_getWidth(ANativeWindow *w) { assert(atomic_load(&w->refs)); return (int)w->w; }
static int ANativeWindow_getHeight(ANativeWindow *w) { assert(atomic_load(&w->refs)); return (int)w->h; }
static void ANativeWindow_release(ANativeWindow *w) { assert(atomic_fetch_sub(&w->refs, 1) > 0); }
static void vkDeviceWaitIdle(int d) { (void)d; assert(vk_producer_depth); }
static void swapchain_destroy(void) { assert(vk_producer_depth); }
static void vkDestroySwapchainKHR(int d, int s, void *p) { (void)d; (void)s; (void)p; }
static void vkDestroySurfaceKHR(int i, int s, void *p) { (void)i; (void)s; (void)p; }
static int vkCreateAndroidSurfaceKHR(int i, const VkAndroidSurfaceCreateInfoKHR *s, void *p, int *surface)
{
    (void)i; (void)p; assert(atomic_load(&s->window->refs)); *surface = 1; return VK_SUCCESS;
}
static int swapchain_create(void) { V.swapchain = 1; return 1; }
static void present_refused(const char *what, int result) { (void)what; (void)result; assert(0); }
/* FOLLOW_WINDOW */

enum { INIT, SHUTDOWN, IMAGE_CREATE, IMAGE_DESTROY, UPLOAD, MIPS, IMAGE_READ, BUFFER_CREATE, WRITE, BUFFER_DESTROY, CLEAR, DRAW,
    BLIT, FILL, FILTER, PRESENT, QUERY_CREATE, ISSUE, RESULT, QUERY_DESTROY, BACKBUFFER, REPORT, DEPTH, FINISH, OPS };
static uint64_t calls[OPS];             /* plain: the lease is the only thing that orders them */
static atomic_int inside;
static h5r_device D; static h5r_image I, J, K; static h5r_buffer B; static h5r_query Q; static h5r_target S, T; static h5r_draw P;
static uint32_t R[4], RR[4]; static int32_t rects[4]; static uint8_t bytes[4]; static uint32_t value;
static void operation(int id)
{
    assert(vk_producer_depth && machine_owned && !atomic_exchange(&inside, 1));
    ++calls[id];
    void_blocking_begin();
    assert(!machine_owned);
    sched_yield();
    void_blocking_end();
    assert(machine_owned && atomic_exchange(&inside, 0));
}
static int vk_init(h5r_device *d) { assert(d == &D); operation(INIT); follow_window(); return 41; }
static void vk_shutdown(h5r_device *d) { assert(d == &D); operation(SHUTDOWN); if (V.window) { ANativeWindow_release(V.window); V.window = NULL; } }
static int vk_image_create(h5r_device *d, h5r_image *i) { assert(d == &D && i == &I); operation(IMAGE_CREATE); return 42; }
static void vk_image_destroy(h5r_device *d, h5r_image *i) { assert(d == &D && i == &I); operation(IMAGE_DESTROY); }
static void vk_image_upload(h5r_device *d, h5r_image *i, uint32_t face, uint32_t level, uint32_t x, uint32_t y,
    uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t pitch, uint32_t slice)
{
    assert(d == &D && i == &I && face == 1 && level == 2 && x == 3 && y == 4 && w == 5 && h == 6 && depth == 7 &&
        data == bytes && pitch == 8 && slice == 9);
    operation(UPLOAD);
}
static void vk_image_mips(h5r_device *d, h5r_image *i) { assert(d == &D && i == &I); operation(MIPS); }
static int vk_image_read(h5r_device *d, h5r_image *i, uint32_t face, uint32_t level, const uint32_t *r, void *out, uint32_t pitch)
{
    assert(d == &D && i == &I && face == 1 && level == 2 && r == R && out == bytes && pitch == 3); operation(IMAGE_READ); return 43;
}
static void *vk_buffer_create(h5r_device *d, h5r_buffer *b) { assert(d == &D && b == &B); operation(BUFFER_CREATE); return bytes; }
static void vk_buffer_write(h5r_device *d, h5r_buffer *b, uint32_t offset, uint32_t size, const void *data, int mode)
{
    assert(d == &D && b == &B && offset == 1 && size == 2 && data == bytes && mode == 3); operation(WRITE);
}
static void vk_buffer_destroy(h5r_device *d, h5r_buffer *b) { assert(d == &D && b == &B); operation(BUFFER_DESTROY); }
static void vk_clear(h5r_device *d, uint32_t n, const int32_t *r, uint32_t flags, uint32_t color, float z, uint32_t stencil)
{
    assert(d == &D && n == 1 && r == rects && flags == 2 && color == 3 && z == 0.5f && stencil == 4); operation(CLEAR);
}
static void vk_draw_measured(h5r_device *d, const h5r_draw *p)
{
    assert(d == &D && p == &P);
    if (expect_fatal) h5r_renderer_failed(1, "mock device lost");
    operation(DRAW);
}
static int vk_blit(h5r_device *d, const h5r_target *s, const uint32_t *sr, const h5r_target *t, const uint32_t *tr, int linear)
{
    assert(d == &D && s == &S && sr == R && t == &T && tr == RR && linear == 1); operation(BLIT); return 44;
}
static void vk_fill(h5r_device *d, const h5r_target *t, const uint32_t *r, uint32_t color)
{
    assert(d == &D && t == &T && r == R && color == 5); operation(FILL);
}
static int vk_filter(h5r_device *d, h5r_image *s, h5r_image *t, h5r_image *tmp, int mode, float con)
{
    assert(d == &D && s == &I && t == &J && tmp == &K && mode == 2 && con == 0.25f); operation(FILTER); return 45;
}
static void vk_present_measured(h5r_device *d) { assert(d == &D); operation(PRESENT); follow_window(); }
static void *vk_query_create(h5r_device *d, uint32_t type) { assert(d == &D && type == 9); operation(QUERY_CREATE); return &value; }
static void vk_query_issue(h5r_device *d, h5r_query *q, uint32_t flags) { assert(d == &D && q == &Q && flags == 2); operation(ISSUE); }
static int vk_query_result(h5r_device *d, h5r_query *q, uint32_t *out) { assert(d == &D && q == &Q && out == &value); operation(RESULT); return 46; }
static void vk_query_destroy(h5r_device *d, h5r_query *q) { assert(d == &D && q == &Q); operation(QUERY_DESTROY); }
static void vk_backbuffer(h5r_device *d) { assert(d == &D); operation(BACKBUFFER); }
static void vk_mem_report(h5r_device *d, char *out, size_t cap) { assert(d == &D && out == (char *)bytes && cap == 4); operation(REPORT); }
static int vk_depth_copy(h5r_device *d, const h5r_target *s, const uint32_t *sr, h5r_image *t, const uint32_t *tr)
{
    assert(d == &D && s == &S && sr == R && t == &I && tr == RR); operation(DEPTH); return 47;
}
static void vk_finish(h5r_device *d) { assert(d == &D); operation(FINISH); }
/* ENTRIES */

static atomic_int stop;
static atomic_uint rounds;
static void *guest(void *unused)
{
    (void)unused;
    while (!atomic_load(&stop)) {
        guest_enter();
        assert(vks_image_create(&D, &I) == 42);
        vks_image_upload(&D, &I, 1, 2, 3, 4, 5, 6, 7, bytes, 8, 9);
        { VKS_PRODUCER_SCOPE; vks_image_mips(&D, &I); assert(vk_producer_depth == 1); }   /* nested preparation */
        assert(vks_image_read(&D, &I, 1, 2, R, bytes, 3) == 43);
        assert(vks_buffer_create(&D, &B) == bytes);
        vks_buffer_write(&D, &B, 1, 2, bytes, 3);
        vks_clear(&D, 1, rects, 2, 3, 0.5f, 4);
        vks_draw(&D, &P);
        assert(vks_blit(&D, &S, R, &T, RR, 1) == 44);
        vks_fill(&D, &T, R, 5);
        assert(vks_filter(&D, &I, &J, &K, 2, 0.25f) == 45);
        assert(vks_query_create(&D, 9) == &value);
        vks_query_issue(&D, &Q, 2);
        assert(vks_query_result(&D, &Q, &value) == 46);
        vks_query_destroy(&D, &Q);
        vks_backbuffer(&D);
        vks_mem_report(&D, (char *)bytes, 4);
        assert(vks_depth_copy(&D, &S, R, &I, RR) == 47);
        vks_present(&D);
        vks_buffer_destroy(&D, &B);
        vks_image_destroy(&D, &I);
        vks_finish(&D);
        assert(machine_owned && !vk_producer_depth);
        guest_leave();
        atomic_fetch_add(&rounds, 1);
    }
    return NULL;
}
static void window_change(ANativeWindow *next)
{
    atomic_store(&window_current, next);
    unsigned serial = atomic_fetch_add(&window_generation, 1) + 1;
    while (atomic_load(&acknowledged) != serial) sched_yield();
}
int main(int argc, char **argv)
{
    windows[0].w = windows[1].w = 64; windows[0].h = windows[1].h = 32;
    atomic_store(&window_current, &windows[0]); atomic_store(&window_generation, 1);
    guest_enter();
    assert(vks_init(&D) == 41 && !vk_producer_depth && atomic_load(&acknowledged) == 1);
    if (argc > 1 && !strcmp(argv[1], "fatal")) { expect_fatal = 1; caller = pthread_self(); vks_draw(&D, &P); return 1; }
    guest_leave();
    pthread_t threads[3];
    for (int i = 0; i < 3; ++i) assert(!pthread_create(&threads[i], NULL, guest, NULL));
    for (int i = 0; i < 40; ++i) {
        window_change(NULL);                                    /* Home: the surface goes away */
        assert(!atomic_load(&windows[0].refs) && !atomic_load(&windows[1].refs));
        window_change(&windows[i & 1]);
        assert(atomic_load(&windows[i & 1].refs) == 1);
    }
    while (atomic_load(&rounds) < 300) sched_yield();
    atomic_store(&stop, 1);
    for (int i = 0; i < 3; ++i) assert(!pthread_join(threads[i], NULL));
    guest_enter(); vks_shutdown(&D); guest_leave();
    assert(!atomic_load(&windows[0].refs) && !atomic_load(&windows[1].refs));
    unsigned n = atomic_load(&rounds);
    for (int id = 0; id < OPS; ++id) assert(calls[id] == (id == INIT || id == SHUTDOWN ? 1u : n));
    puts("PASS one producer at a time through every entry point, arguments and results verbatim, window handover");
    return 0;
}
