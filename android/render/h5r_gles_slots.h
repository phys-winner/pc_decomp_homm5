#pragma once
#include <stdatomic.h>
/* Display slots (h5r_slots.c), on the thread that owns the EGL context, around the driver's swap. */
typedef EGLBoolean (*gl_slot_time_fn)(EGLDisplay, EGLSurface, EGLnsecsANDROID);
typedef EGLBoolean (*gl_slot_id_fn)(EGLDisplay, EGLSurface, EGLuint64KHR *);
typedef EGLBoolean (*gl_slot_timing_fn)(EGLDisplay, EGLSurface, EGLint, const EGLint *, EGLnsecsANDROID *);
typedef EGLBoolean (*gl_slot_stamps_fn)(EGLDisplay, EGLSurface, EGLuint64KHR, EGLint, const EGLint *, EGLnsecsANDROID *);
static struct {
    gl_slot_time_fn time;
    gl_slot_id_fn id;
    gl_slot_timing_fn timing;
    gl_slot_stamps_fn stamps;
    int resolved, on, stamped, no_shown;
    struct { EGLuint64KHR id; int64_t start, slot, queued; } sent[8];
    unsigned count;
} GS;
static _Atomic int gl_slots_new_surface; /* producer: another window surface, maybe with the old handle */

static void gl_slots_before_swap(EGLDisplay display, EGLSurface surface, const h5r_frame_slot *frame)
{
    if (!GS.resolved) {
        const char *names = eglQueryString(display, EGL_EXTENSIONS);
        GS.resolved = 1;
        if (names && strstr(names, "EGL_ANDROID_get_frame_timestamps") && strstr(names, "EGL_ANDROID_presentation_time")) {
            GS.time = (gl_slot_time_fn)eglGetProcAddress("eglPresentationTimeANDROID");
            GS.id = (gl_slot_id_fn)eglGetProcAddress("eglGetNextFrameIdANDROID");
            GS.timing = (gl_slot_timing_fn)eglGetProcAddress("eglGetCompositorTimingANDROID");
            GS.stamps = (gl_slot_stamps_fn)eglGetProcAddress("eglGetFrameTimestampsANDROID");
        }
    }
    if (!GS.time || !GS.id || !GS.timing || !GS.stamps) return;
    if (atomic_exchange(&gl_slots_new_surface, 0)) {
        GS.on = -1;
        GS.stamped = 0;
        GS.count = 0;
        GS.no_shown = 0;
        memset(GS.sent, 0, sizeof GS.sent);
    }
    if (frame->wanted && GS.on < 0) {
        GS.on = eglSurfaceAttrib(display, surface, EGL_TIMESTAMPS_ANDROID, EGL_TRUE) == EGL_TRUE;
        if (!GS.on) eglGetError();
    }
    if (GS.on <= 0 || (!frame->wanted && !GS.stamped)) return;
    /* Half a refresh early: the compositor's own estimate of the slot may differ by a little. */
    if (frame->slot) GS.stamped = GS.time(display, surface, frame->slot - frame->interval / 2) == EGL_TRUE;
    else if (GS.stamped) { GS.time(display, surface, INT64_MIN); GS.stamped = 0; } /* Android's automatic time */
    EGLuint64KHR id = 0;
    unsigned at = GS.count % 8u;
    GS.sent[at].id = GS.id(display, surface, &id) ? id : 0;
    GS.sent[at].start = frame->start;
    GS.sent[at].slot = frame->slot;
    GS.sent[at].queued = (int64_t)void_perf_now_ns();
}

static void gl_slots_after_swap(EGLDisplay display, EGLSurface surface, const h5r_frame_slot *frame)
{
    static const EGLint timing[3] = { EGL_COMPOSITE_DEADLINE_ANDROID, EGL_COMPOSITE_INTERVAL_ANDROID, EGL_COMPOSITE_TO_PRESENT_LATENCY_ANDROID };
    if (GS.on <= 0 || !frame->wanted) return;
    EGLnsecsANDROID t[3] = { 0, 0, 0 };
    if (GS.timing(display, surface, 3, timing, t)) h5r_slots_grid(t[0] + t[2], t[1], t[2]);
    /* The image queued a few frames ago is finished by now; nothing waits for it. */
    const unsigned back = 4;
    unsigned at = (GS.count - back) % 8u;
    if (GS.count >= back && GS.sent[at].id) {
        static const EGLint names[2] = { EGL_RENDERING_COMPLETE_TIME_ANDROID, EGL_DISPLAY_PRESENT_TIME_ANDROID };
        EGLnsecsANDROID done[2] = { 0, 0 };         /* negative: pending or unknown */
        EGLBoolean known = GS.stamps(display, surface, GS.sent[at].id, GS.no_shown ? 1 : 2, names, done);
        if (!known && !GS.no_shown && GS.stamps(display, surface, GS.sent[at].id, 1, names, done))
            known = GS.no_shown = 1;                /* this panel does not tell when it showed an image */
        if (known && done[0] > 0) {
            int64_t ready = done[0] > GS.sent[at].queued ? done[0] : GS.sent[at].queued, shown = done[1] > 0 ? done[1] : 0;
            h5r_slots_done(GS.sent[at].start, GS.sent[at].slot, ready, shown);
#ifdef H5R_SLOTS_TRACE
            h5r_slot_trace row = { GS.sent[at].start, GS.sent[at].slot, GS.sent[at].queued, ready, shown, t[0] + t[2] };
            h5r_slots_trace(&row);
#endif
        }
    }
    ++GS.count;
    eglGetError();
}
