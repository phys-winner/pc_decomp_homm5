/* The verdict of the last pool trial on a map (h5r_geometry.h), kept for the next start: pool-verdict.txt in the folder of the
 * kept programs, "pool-verdict 1 <engine build> <driver>", then "resident" or "gather". Another build, another driver, a file
 * that is cut off or cannot be read: no verdict. */
#ifndef H5R_POOL_VERDICT_H
#define H5R_POOL_VERDICT_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 0 none, else as h5r_geometry_policy.map: 1 resident, 2 gather. */
static int h5r_pool_verdict_text(char *to, size_t size, const char *build, uint64_t driver, int verdict)
{
    int n = snprintf(to, size, "pool-verdict 1 %s %016llx\n%s\n", build, (unsigned long long)driver, verdict == 2 ? "gather" : "resident");
    return n > 0 && (size_t)n < size ? n : 0;
}

static int h5r_pool_verdict_read(const char *folder, const char *build, uint64_t driver)
{
    char path[1200], have[200], want[200];
    if ((size_t)snprintf(path, sizeof path, "%s/pool-verdict.txt", folder) >= sizeof path) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(have, 1, sizeof have, f);
    fclose(f);
    for (int verdict = 1; verdict <= 2; ++verdict) {
        int length = h5r_pool_verdict_text(want, sizeof want, build, driver, verdict);
        if (length && n == (size_t)length && !memcmp(have, want, n)) return verdict;
    }
    return 0;
}

static int h5r_pool_verdict_write(const char *folder, const char *build, uint64_t driver, int verdict)
{
    char path[1200], temporary[1204], text[200];
    int length = h5r_pool_verdict_text(text, sizeof text, build, driver, verdict);
    if (!length || (size_t)snprintf(path, sizeof path, "%s/pool-verdict.txt", folder) >= sizeof path) return 0;
    snprintf(temporary, sizeof temporary, "%s.tmp", path);
    FILE *f = fopen(temporary, "wb");
    if (!f) return 0;
    int good = fwrite(text, 1, (size_t)length, f) == (size_t)length;
    if (fclose(f)) good = 0;
    if (good && !rename(temporary, path)) return 1;
    remove(temporary);
    return 0;
}
#endif
