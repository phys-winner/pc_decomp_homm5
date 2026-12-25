/* Shared by all editions. Renderer bookkeeping and I/O run on the producer; all GL calls
 * use the existing h5q proxies when the context belongs to the submit worker.
 * No additional locks. Files share the old layer's
 * app-cache gl/programs directory, with a separate h5r- filename namespace. */
#ifndef H5R_GL_PROGRAM_CACHE_H
#define H5R_GL_PROGRAM_CACHE_H
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define H5PC_VERSION 1u
#define H5PC_LIMIT (32ull << 20)
typedef struct { uint64_t a, b; } h5pc_hash;
typedef struct {
    uint32_t magic, version, format, size;
    h5pc_hash key, checksum;
} h5pc_header;
static struct {
    int initialized, enabled;
    char dir[1024];
    h5pc_hash driver;
    uint64_t bytes, hits, misses, stores, failures;
    unsigned entries;
} h5pc;

static h5pc_hash h5pc_digest(h5pc_hash h, const void *data, size_t size)
{
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i = 0; i < size; ++i) {
        h.a = (h.a ^ p[i]) * UINT64_C(1099511628211);
        h.b = (h.b ^ p[i]) * UINT64_C(14029467366897019727);
        h.b ^= h.b >> 29;
    }
    return h;
}

static h5pc_hash h5pc_string(h5pc_hash h, const char *s)
{
    /* Include the terminator so fields cannot alias by concatenation. */
    return h5pc_digest(h, s ? s : "", strlen(s ? s : "") + 1);
}

static void h5pc_scan(void)
{
    h5pc.bytes = 0; h5pc.entries = 0;
    DIR *dir = opendir(h5pc.dir);
    if (!dir) return;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        char path[1400];
        struct stat st;
        int n = snprintf(path, sizeof path, "%s/%s", h5pc.dir, entry->d_name);
        if (n > 0 && (size_t)n < sizeof path && !stat(path, &st) && S_ISREG(st.st_mode)) {
            h5pc.bytes += (uint64_t)st.st_size;
            ++h5pc.entries;
        }
    }
    closedir(dir);
}

static void h5pc_init(void)
{
    if (h5pc.initialized) return;
    h5pc.initialized = 1;
    GLint formats = 0;
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);
    const char *root = void_cache_dir(), *data = void_data_dir();
    char flag[1200];
    int n = data ? snprintf(flag, sizeof flag, "%s/gl-program-cache-off", data) : -1;
    int off = n > 0 && (size_t)n < sizeof flag && !access(flag, F_OK);
    n = root && *root ? snprintf(h5pc.dir, sizeof h5pc.dir, "%s/programs", root) : -1;
    if (n > 0 && (size_t)n < sizeof h5pc.dir) {
        if (formats > 0 && !off) {
            mkdir(h5pc.dir, 0700);
            DIR *dir = opendir(h5pc.dir);
            if (dir) { h5pc.enabled = 1; closedir(dir); }
        }
        h5pc_scan();
    } else h5pc.dir[0] = 0;
    h5pc_hash seed = { UINT64_C(14695981039346656037), UINT64_C(7809847782465536322) };
    h5pc.driver = h5pc_string(seed, "h5r-program-cache-v1");
    h5pc.driver = h5pc_string(h5pc.driver, (const char *)glGetString(GL_VENDOR));
    h5pc.driver = h5pc_string(h5pc.driver, (const char *)glGetString(GL_RENDERER));
    h5pc.driver = h5pc_string(h5pc.driver, (const char *)glGetString(GL_VERSION));
    LOGGL("program cache: dir=%s entries=%u enabled=%d formats=%d off=%d",
        h5pc.dir[0] ? h5pc.dir : "(unavailable)", h5pc.entries, h5pc.enabled, formats, off);
}

static h5pc_hash h5pc_key(const char *vs, const char *ps)
{
    /* All attribute/output locations, UBO and sampler bindings are explicit
     * in the final GLSL. No API attribute/output bindings, transform feedback,
     * separable-program state or other pre-link overrides are used. Bump this
     * descriptor/version if that contract changes. The retrievable hint does
     * not affect executable semantics, but is recorded here as well. */
    h5pc_hash h = h5pc_string(h5pc.driver,
        "monolithic;GLSL-layout-bindings;no-prelink-overrides;retrievable=1;v1");
    return h5pc_string(h5pc_string(h, vs), ps);
}

static void h5pc_path(h5pc_hash key, char path[1200])
{
    snprintf(path, 1200, "%s/h5r-%016llx%016llx.bin", h5pc.dir,
        (unsigned long long)key.a, (unsigned long long)key.b);
}

static GLuint h5pc_load(h5pc_hash key)
{
    if (!h5pc.enabled) return 0;
    char path[1200];
    h5pc_path(key, path);
    FILE *f = fopen(path, "rb");
    if (!f) { ++h5pc.misses; return 0; }
    h5pc_header head;
    void *binary = NULL;
    GLuint program = 0;
    int valid = fread(&head, sizeof head, 1, f) == 1 &&
        head.magic == 0x43503548u && head.version == H5PC_VERSION &&
        head.key.a == key.a && head.key.b == key.b && head.size &&
        head.size <= H5PC_LIMIT - sizeof head;
    if (valid) {
        binary = malloc(head.size);
        valid = binary && fread(binary, 1, head.size, f) == head.size && fgetc(f) == EOF;
    }
    fclose(f);
    if (valid) {
        h5pc_hash sum = h5pc_digest(key, &head.format, sizeof head.format);
        sum = h5pc_digest(sum, binary, head.size);
        valid = sum.a == head.checksum.a && sum.b == head.checksum.b;
    }
    if (valid) {
        program = glCreateProgram();
        void_blocking_begin();
        glProgramBinary(program, head.format, binary, (GLsizei)head.size);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        void_blocking_end();
        if (!linked) {
            /* A stale driver binary may raise INVALID_OPERATION. Consume the
             * cache rejection so the normal startup GL probe can still pass. */
            (void)glGetError();
            glDeleteProgram(program); program = 0;
        }
    }
    free(binary);
    if (program) { ++h5pc.hits; return program; }
    /* Only invalidate our exact file, never the old renderer's cache. */
    unlink(path);
    ++h5pc.misses; ++h5pc.failures;
    return 0;
}

static void h5pc_store(h5pc_hash key, GLuint program)
{
    if (!h5pc.enabled) return;
    GLint size = 0;
    glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &size);
    if (size <= 0) { ++h5pc.failures; return; }
    /* Stop writing at the cap; rescan accounts for other processes, failed
     * entries removed above, old-layer files and stale temporary files. */
    h5pc_scan();
    if ((uint64_t)size + sizeof(h5pc_header) + h5pc.bytes > H5PC_LIMIT) return;
    void *binary = malloc((size_t)size);
    if (!binary) { ++h5pc.failures; return; }
    GLsizei written = 0;
    GLenum format = 0;
    glGetProgramBinary(program, size, &written, &format, binary);
    if (written <= 0 || written > size) { free(binary); ++h5pc.failures; return; }
    h5pc_header head = {0};
    head.magic = 0x43503548u; head.version = H5PC_VERSION;
    head.format = format; head.size = (uint32_t)written; head.key = key;
    head.checksum = h5pc_digest(key, &head.format, sizeof head.format);
    head.checksum = h5pc_digest(head.checksum, binary, head.size);
    char path[1200], temp[1250];
    h5pc_path(key, path);
    snprintf(temp, sizeof temp, "%s.%ld.tmp", path, (long)getpid());
    FILE *f = fopen(temp, "wb");
    int ok = 0;
    if (f) {
        ok = fwrite(&head, sizeof head, 1, f) == 1 &&
            fwrite(binary, 1, head.size, f) == head.size;
        if (fclose(f)) ok = 0;
        if (ok) ok = !rename(temp, path);
    }
    if (ok) ++h5pc.stores;
    else { unlink(temp); ++h5pc.failures; }
    free(binary);
}

static void h5pc_report(void)
{
    if (!void_verbose && !h5pc.failures) return;
    LOGGL("program cache: hits=%llu misses=%llu stores=%llu failures=%llu",
        (unsigned long long)h5pc.hits, (unsigned long long)h5pc.misses,
        (unsigned long long)h5pc.stores, (unsigned long long)h5pc.failures);
}
#endif
