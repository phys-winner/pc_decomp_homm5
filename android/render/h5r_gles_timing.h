/* Raw GL callbacks included before the queue macros. Keys/frame numbers are copied
 * into each command, never read from producer state on the worker. Called only
 * with the existing verbose switch: no clocks/statistics/logs/new commands off. */
#ifndef H5R_GLES_TIMING_H
#define H5R_GLES_TIMING_H
static unsigned h5gl_geometry_dirty; /* producer: reject compilation/link frames */
#ifndef H5GL_NOW_NS
static uint64_t h5gl_now_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * UINT64_C(1000000000) + (uint64_t)now.tv_nsec;
}
#else
#define h5gl_now_ns H5GL_NOW_NS
#endif
typedef struct { uint64_t a, b, frame; } h5gl_timing_identity;
static h5gl_timing_identity h5gl_timing_key; /* producer only */
typedef struct {
    GLuint object;
    GLenum stage;
    int link;
    h5gl_timing_identity key;
} h5gl_timing_args;
static struct { uint64_t count, total_ns, longest_ns; } h5gl_timing; /* context owner only */
static void h5gl_timing_context(uint64_t a, uint64_t b, uint64_t frame)
{
    h5gl_timing_key = (h5gl_timing_identity){a, b, frame};
}
static void h5gl_timing_summary(void)
{
    LOGGL("shader-timing summary count=%llu total_ns=%llu longest_ns=%llu",
        (unsigned long long)h5gl_timing.count, (unsigned long long)h5gl_timing.total_ns,
        (unsigned long long)h5gl_timing.longest_ns);
}
static void h5gl_timing_run(void *data)
{
    const h5gl_timing_args *args = data;
    uint64_t start = h5gl_now_ns();
    if (args->link) glLinkProgram(args->object);
    else glCompileShader(args->object);
    uint64_t elapsed = h5gl_now_ns() - start;
    ++h5gl_timing.count;
    h5gl_timing.total_ns += elapsed;
    if (elapsed > h5gl_timing.longest_ns) h5gl_timing.longest_ns = elapsed;
    LOGGL("shader-timing op=%s key=%016llx%016llx frame=%llu wall_ns=%llu",
        args->link ? "link" : args->stage == GL_VERTEX_SHADER ? "compile-vs" : "compile-ps",
        (unsigned long long)args->key.a, (unsigned long long)args->key.b,
        (unsigned long long)args->key.frame, (unsigned long long)elapsed);
    /* Preserve a summary even if the process never reaches shutdown. */
    h5gl_timing_summary();
}
#endif
