/* Only host-owned immutable compressed blocks may enter this converter.
 * Returns ordinary d3d_format_convert ownership; the synchronous converter waits before return. */
#ifndef H5R_DXT_PARALLEL_H
#define H5R_DXT_PARALLEL_H
#include <sched.h>
typedef struct h5r_dxt_job h5r_dxt_job;
h5r_dxt_job *h5r_dxt_submit(int conv,const uint8_t *src,uint32_t w,uint32_t h,
    uint32_t pitch,const cpu_set_t *creator);
const void *h5r_dxt_wait(h5r_dxt_job *job);
void h5r_dxt_release(h5r_dxt_job *job);
/* Call only after all submitted jobs have been released. */
void h5r_dxt_stop(void);
const void *h5r_dxt_convert(const d3d_format *f, const uint8_t *src, uint32_t width,
    uint32_t height, uint32_t pitch, void **owned, size_t *size, int render_target,
    const cpu_set_t *creator_cpus); /* fallback only; permitted helper mask is queried separately */
#endif
