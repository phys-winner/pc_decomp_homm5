/* The launcher's native records in the game's process, every edition: the crash journal and the
 * renderer failure record.
 *
 * Launch.attach (the shared launcher base, in this edition's own process: the main one for Tribes of
 * the East, ":vanilla", ":hof") names the file in PORT_CRASH_JOURNAL: fatal-<edition>.bin in the
 * launcher's private state. Before Android 11 the system keeps no exit reasons, so this file is what
 * tells the launcher, at its next start, that this edition's process died of a signal (and which),
 * and whether it had shown a frame: byte 0 the signal with the process id, byte 5 a 1 with the process
 * id once the first frame was presented (launcher/native/replacements/crash_marker.h, read by
 * Launch.fatalSignal and Launch.reachedFrame). Android 11+ reads the system's exit reason first; the
 * journal is still written there.
 *
 * The descriptor is opened once, when the host installs its fault handlers (core.c
 * void_install_fault_handlers); the handler only calls pwrite on it (async-signal-safe) before it
 * writes homm5.log and hands the signal to the handler that was there before (debuggerd).
 *
 * The renderer failure policy (owner's decision, 24 November 2026;
 * launcher/native/replacements/renderer_failure.h): when the launcher's renderer cannot start (its
 * driver did not load or is another device, the instance, device, surface, swap chain or EGL context
 * could not be made) or its GPU device is lost (VK_ERROR_DEVICE_LOST, EGL_CONTEXT_LOST), this start
 * stops. No backend replaces another and no driver replaces the chosen one. h5r_renderer_failed
 * writes the record PORT_RENDERER_FAILURE names and ends the game the way its own exit does
 * (android_main.c: GameActivity.onGameExit opens the launcher), and the launcher then offers the next
 * renderer of its list. A device loss more than renderers.failureWindowSeconds after the first
 * presented frame is still recorded and ends the game; the launcher then shows it as an ordinary
 * failure without the offer.
 *
 * QA switch, off by default: `adb shell setprop debug.homm5.renderer_fail start` makes the selected
 * renderer report a start failure, `lost` a device loss 120 frames after the first present;
 * `start:<id>` / `lost:<id>` only when the launcher's renderer is <id> (PORT_RENDERER, e.g. vulkan,
 * vulkan-turnip, gles), so that the renderer the launcher offers next starts normally. */
#include "h5r_internal.h"
#include "replacements/crash_marker.h"
#include "replacements/renderer_failure.h"
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/system_properties.h>
#include <unistd.h>

void void_android_return_to_launcher(void);
void void_process_exit(uint32_t code, int run_detach);

static int journal = -1;
static atomic_int presented;

void void_crash_journal_open(void)
{
    if (journal < 0) journal = port_crash_marker_open();
    port_renderer_failure_init();
    void_log("[void] crash journal %s; renderer failure record %s", journal >= 0 ? "open" : "not requested (no PORT_CRASH_JOURNAL: started without the launcher)",
        port_renderer_failure_global.path[0] ? "requested" : "not requested");
}

void void_crash_journal_signal(int signo)
{
    port_crash_marker_signal(journal, signo);
}

/* h5r_device.c, after the backend presented a frame. */
void h5r_journal_present(void)
{
    if (journal >= 0 && !atomic_exchange(&presented, 1)) port_crash_marker_present(journal);
}

/* ------------------------------------------------------- renderer failure */
static char start_error[PORT_RENDERER_FAILURE_REASON_MAX];
static atomic_int frames_shown, failing;

void h5r_start_error(const char *format, ...)
{
    if (start_error[0]) return;                     /* the first reason is the cause */
    va_list args;
    va_start(args, format);
    vsnprintf(start_error, sizeof start_error, format, args);
    va_end(args);
}

const char *h5r_start_error_text(void) { return start_error; }

/* debug.homm5.renderer_fail as "<kind>[:<renderer id>]": 1 when it asks for `kind` with this start's renderer. */
static int qa_failure(const char *kind)
{
    char value[PROP_VALUE_MAX] = "";
    if (__system_property_get("debug.homm5.renderer_fail", value) <= 0) return 0;
    size_t n = strlen(kind);
    if (strncmp(value, kind, n) || (value[n] && value[n] != ':')) return 0;
    if (!value[n]) return 1;
    const char *renderer = getenv("PORT_RENDERER");
    return renderer && !strcmp(value + n + 1, renderer);
}

int h5r_renderer_qa_start(void) { return qa_failure("start"); }

/* The backend's swap (eglSwapBuffers true; vkQueuePresentKHR VK_SUCCESS or VK_SUBOPTIMAL_KHR). */
void h5r_renderer_presented(void)
{
    port_renderer_presented();
    int shown = atomic_fetch_add(&frames_shown, 1) + 1;
    if (shown == 120 && qa_failure("lost"))
        h5r_renderer_failed(1, h5r_selected_backend() == H5R_BACKEND_VULKAN
            ? "QA debug.homm5.renderer_fail: simulated VK_ERROR_DEVICE_LOST (-4)"
            : "QA debug.homm5.renderer_fail: simulated EGL_CONTEXT_LOST");
}

int h5r_renderer_has_presented(void) { return atomic_load(&frames_shown) > 0; }

/* Private recovery metadata, never a permanent GPU blacklist. Java consumes only a
 * matching edition/build/system/driver record and leaves Vulkan available for retry. */
static void system_vulkan_failure_marker(const char *record)
{
    const char *edition = getenv("PORT_DISTRIBUTION");
    const char *slash = strrchr(record, '/');
    if (!slash || !edition || (strcmp(edition, "toe") && strcmp(edition, "vanilla") && strcmp(edition, "hof"))) return;
    char path[PORT_RENDERER_FAILURE_PATH_MAX], part[PORT_RENDERER_FAILURE_PATH_MAX];
    int n = snprintf(path, sizeof path, "%.*s/homm5-system-vulkan-lost-%s", (int)(slash - record), record, edition);
    if (n <= 0 || (size_t)n >= sizeof path || snprintf(part, sizeof part, "%s.tmp", path) >= (int)sizeof part) return;
    FILE *f = fopen(part, "w");
    if (!f) return;
    fprintf(f, "event=%lld-%d\nedition=%s\n", (long long)port_renderer_failure_uptime(), (int)getpid(), edition);
    const char *keys[] = { "build", "system", "device", "driver", "driver_version" };
    const char *env[] = { "HOMM5_VK_BUILD", "HOMM5_VK_SYSTEM", "HOMM5_VK_DEVICE", "HOMM5_VK_DRIVER", "HOMM5_VK_DRIVER_VERSION" };
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; ++i) {
        const char *value = getenv(env[i]);
        fprintf(f, "%s=", keys[i]);
        if (value) for (; *value; ++value) fputc((unsigned char)*value < 32 ? ' ' : *value, f);
        fputc('\n', f);
    }
    int ok = !ferror(f) && !fflush(f) && !fsync(fileno(f));
    if (fclose(f)) ok = 0;
    if (ok && rename(part, path)) H5R_LOG("could not record system Vulkan recovery: %d", errno);
}

void h5r_renderer_failed(int device_lost, const char *reason)
{
    /* One report: a lost device fails every call that follows on any thread. */
    if (atomic_exchange(&failing, 1)) for (;;) pause();
    const char *renderer = getenv("PORT_RENDERER");
    H5R_LOG("renderer failure (%s, %s, %d frames shown): %s", device_lost ? "device lost" : "did not start",
        renderer && *renderer ? renderer : "?", atomic_load(&frames_shown), reason);
    int written = port_renderer_failed(reason, device_lost);
    if (written) H5R_LOG("renderer failure record not written (%d): started without the launcher?", written);
    /* A live D3D9 device cannot move to GLES. Recover at the next launcher visit,
     * in this edition only, then allow an explicit Vulkan retry. QA never quarantines. */
    if (device_lost && !written && renderer && !strcmp(renderer, "vulkan") && strncmp(reason, "QA ", 3)) {
        system_vulkan_failure_marker(port_renderer_failure_global.path);
    }
    /* The game's own exit: the launcher opens (GameActivity.onGameExit) and offers the next renderer. */
    void_android_return_to_launcher();
    void_process_exit(device_lost ? 3u : 2u, 0);
    _exit(device_lost ? 3 : 2);
}
