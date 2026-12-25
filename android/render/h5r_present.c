/* Frame statistics and the aspect fit shared by the native backends. */
#include "h5r_internal.h"
#include "../host/trail.h"
#include <malloc.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

h5r_mem_stats h5r_mem;

uint32_t void_vm_available(void);
uint32_t void_vm_user_top(void);

/* Every 5 minutes (30 s with the verbose file) and when the device changes: the process's resident memory, the host heap, the guest's
 * reserved address space, what the backend holds (images, buffers with their copies) and its own
 * blocks and caches. A run of map loads and menu returns shows growth that does not come back
 * (wiki note 06: PSS together with the renderer's own counters). */
static void mem_line(h5r_device *d, const char *why)
{
    long pages = 0, resident = 0;
    FILE *f = fopen("/proc/self/statm", "r");
    if (f) { if (fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0; fclose(f); }
    double rss = (double)resident * (double)sysconf(_SC_PAGESIZE) / 1048576.0;
    struct mallinfo mi = mallinfo();
    uint32_t guest = void_vm_user_top() - void_vm_available();
    char backend[512] = "";
    if (d->be && d->be->mem_report) d->be->mem_report(d, backend, sizeof backend);
    void_log("[h5r] mem (%s, frame %u): rss %.0f MiB, host heap %.1f MiB, guest %.0f MiB; images %u (%.1f MiB), "
             "buffers %u in %u copies (%.1f MiB); %s", why, d->frame, rss, (double)mi.uordblks / 1048576.0,
             (double)guest / 1048576.0, h5r_mem.images, (double)h5r_mem.image_bytes / 1048576.0, h5r_mem.buffers,
             h5r_mem.versions, (double)h5r_mem.version_bytes / 1048576.0, backend);
}

/* Fit `sw` x `sh` into `dw` x `dh` keeping the aspect ratio, centred. */
void h5r_fit(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    if (!sw || !sh || !dw || !dh) { *x = *y = 0; *w = (int32_t)dw; *h = (int32_t)dh; return; }
    double s = (double)dw / sw < (double)dh / sh ? (double)dw / sw : (double)dh / sh;
    int32_t fw = (int32_t)(sw * s + 0.5), fh = (int32_t)(sh * s + 0.5);
    /* within a pixel of the window: fill it (no 1-pixel bars from rounding) */
    if ((uint32_t)fw + 1 >= dw) fw = (int32_t)dw;
    if ((uint32_t)fh + 1 >= dh) fh = (int32_t)dh;
    *w = fw; *h = fh;
    *x = ((int32_t)dw - fw) / 2;
    *y = ((int32_t)dh - fh) / 2;
}

/* Every minute (5 s with the verbose file), as the GLES layer's "[gl] frame" line: the game's thread per frame
 * (wall, its CPU time, the machine wait), the backend's present call, draws. */
void h5r_frame_presented(h5r_device *d, const char *backend, uint64_t present_ns, uint64_t pace_ns)
{
    static uint64_t start, cpu_start, wait_start, upload_start, texture_start, stream_start, pool_start;
    static uint64_t pool_indices_start, sparse_vertices_start, sparse_indices_start, direct_up_start;
    static uint32_t spans_start, discards_start, mismatch_start;
    static uint32_t frame_start;
    static uint64_t present_start;
    static uint64_t draws, prims, streamed, passes, loads, drops, query_start, gpu_start;
    static uint64_t event_polls_start, occlusion_polls_start, poll_flushes_start, event_flushes_start;
    static uint64_t sub_replies0, sub_reply0, sub_present0, sub_busy0;
    uint32_t frame_draws = d->frame_draws;
    draws += frame_draws;
    prims += d->frame_prims;
    streamed += d->frame_streamed;
    passes += d->frame_passes;
    loads += d->frame_loads;
    drops += d->frame_depth_drops;
    d->frame_depth_drops = 0;
    d->frame_draws = d->frame_prims = d->frame_streamed = d->frame_passes = d->frame_loads = 0;
    struct timespec cpu_now;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu_now);
    uint64_t now = void_monotonic_ns(), cpu = (uint64_t)cpu_now.tv_sec * 1000000000ull + (uint64_t)cpu_now.tv_nsec;
    uint64_t wait = void_lock_wait_ns();
    void_session_frame_t session = { .now = now, .cpu = cpu, .wait = wait, .pace = pace_ns, .present = present_ns,
        .query = d->query_wait_ns, .gpu = d->gpu_ns, .textures = d->upload_texture, .frame = d->frame, .draws = frame_draws,
        .width = d->backbuffer ? d->backbuffer->width : 0, .height = d->backbuffer ? d->backbuffer->height : 0 };
    void_session_frame(&session);
    void_trail_frame();
    /* a new device (the game recreates it when its video settings change) starts the statistics anew */
    static uint64_t mem_at;
    /* Present increments the zero-initialized counter before calling us. A new device can
     * occupy the exact same address as the one that owned the previous window. */
    if (d->frame == 1) { start = 0; mem_line(d, "device"); mem_at = now; }
    else if (now - mem_at >= (void_verbose ? 30000000000ull : 300000000000ull)) { mem_line(d, "periodic"); mem_at = now; }
    uint32_t frames = d->frame - frame_start;
    if (start && (void_verbose ? now - start < 5000000000ull && frames < 600 : now - start < 60000000000ull)) return;
    uint64_t sub_replies = 0, sub_reply_ns = 0, sub_present_ns = 0, sub_busy_ns = 0;
    int sub_on = h5r_gles_submit_counters(&sub_replies, &sub_reply_ns, &sub_present_ns, &sub_busy_ns);
    if (start && frames)
        void_log("[h5r] frame %u (%s): %.1f fps; per frame %.2f ms wall, %.2f ms cpu, %.2f ms machine wait, %.2f ms present, "
                 "%.0f draws (%.0f streamed), %.0f primitives, %.1f KiB uploads (%.1f textures, %.1f streamed); "
                 "%.1f passes, %.1f loads, %.1f depth drops, %.2f ms query wait, %.2f ms GPU; pool %.1f KiB, %.0f spans, %.2f discards, %u mismatches; "
                 "queries %.1f event polls, %.1f occlusion polls, %.2f poll flushes, %.2f event flushes; "
                 "%.1f KiB pool indices, %.1f KiB sparse vertices, %.1f KiB sparse indices, %.1f KiB direct UP; "
                 "pool %.1f measured, %.1f compacted, %.1f -> %.1f vertices/measured draw",
                 d->frame, backend, frames * 1e9 / (double)(now - start), (double)(now - start) / 1e6 / frames,
                 (double)(cpu - cpu_start) / 1e6 / frames, (double)(wait - wait_start) / 1e6 / frames, (double)(present_ns - present_start) / 1e6 / frames,
                 (double)draws / frames, (double)streamed / frames, (double)prims / frames,
                 (double)(d->upload_bytes - upload_start) / 1024.0 / frames,
                 (double)(d->upload_texture - texture_start) / 1024.0 / frames,
                 (double)(d->upload_stream - stream_start) / 1024.0 / frames,
                 (double)passes / frames, (double)loads / frames, (double)drops / frames, (double)(d->query_wait_ns - query_start) / 1e6 / frames,
                 (double)(d->gpu_ns - gpu_start) / 1e6 / frames, (double)(d->upload_pool - pool_start) / 1024.0 / frames,
                 (double)(d->pool_spans - spans_start) / frames, (double)(d->pool_discards - discards_start) / frames,
                 d->pool_mismatch - mismatch_start,
                 (double)(d->query_event_polls - event_polls_start) / frames,
                 (double)(d->query_occlusion_polls - occlusion_polls_start) / frames,
                 (double)(d->query_poll_flushes - poll_flushes_start) / frames,
                 (double)(d->query_event_flushes - event_flushes_start) / frames,
                 (double)(d->upload_pool_indices - pool_indices_start) / 1024.0 / frames,
                 (double)(d->upload_sparse_vertices - sparse_vertices_start) / 1024.0 / frames,
                 (double)(d->upload_sparse_indices - sparse_indices_start) / 1024.0 / frames,
                 (double)(d->upload_direct_up - direct_up_start) / 1024.0 / frames,
                 (double)d->pool_range_draws / frames, (double)d->pool_compact_draws / frames,
                 d->pool_range_draws ? (double)d->pool_input_vertices / d->pool_range_draws : 0.0,
                 d->pool_range_draws ? (double)d->pool_output_vertices / d->pool_range_draws : 0.0);
    if (void_verbose && start && frames && sub_on)
        void_log("[h5r] submit %u: per frame %.1f replies, %.2f ms reply wait, %.2f ms present wait, %.2f ms worker",
                 d->frame, (double)(sub_replies - sub_replies0) / frames,
                 (double)(sub_reply_ns - sub_reply0) / 1e6 / frames,
                 (double)(sub_present_ns - sub_present0) / 1e6 / frames,
                 (double)(sub_busy_ns - sub_busy0) / 1e6 / frames);
    if (sub_on) { sub_replies0 = sub_replies; sub_reply0 = sub_reply_ns; sub_present0 = sub_present_ns; sub_busy0 = sub_busy_ns; }
    start = now; cpu_start = cpu; wait_start = wait; frame_start = d->frame; upload_start = d->upload_bytes;
    texture_start = d->upload_texture; stream_start = d->upload_stream; query_start = d->query_wait_ns;
    pool_indices_start = d->upload_pool_indices;
    sparse_vertices_start = d->upload_sparse_vertices;
    sparse_indices_start = d->upload_sparse_indices;
    direct_up_start = d->upload_direct_up;
    event_polls_start = d->query_event_polls; occlusion_polls_start = d->query_occlusion_polls;
    poll_flushes_start = d->query_poll_flushes; event_flushes_start = d->query_event_flushes;
    gpu_start = d->gpu_ns;
    pool_start = d->upload_pool; spans_start = d->pool_spans; discards_start = d->pool_discards;
    mismatch_start = d->pool_mismatch;
    d->pool_range_draws = d->pool_compact_draws = 0;
    d->pool_input_vertices = d->pool_output_vertices = 0;
    present_start = present_ns;
    draws = prims = streamed = passes = loads = drops = 0;
}
