/* Split independent DXT block rows, retaining the existing decoder's exact
 * rounding/alpha semantics. No guest, GL, renderer state or callbacks on helpers.
 * Two persistent helpers decode directly into the final output. Eight jobs and
 * 32 MiB of compressed plus expanded storage bound speculative work. */
#define _GNU_SOURCE 1
#include "h5r_internal.h"
#include "h5r_dxt_parallel.h"
#include <pthread.h>
#include <sched.h>

/* Separate from h5q_creator_mask: that mask is the pinned caller's restore
 * state, not the CPUs on which new native helpers are allowed to execute.
 * The existing scope applies the configured full CPU set, intersected by the
 * kernel with the process cpuset, then restores this worker's exact pin. */
static _Thread_local cpu_set_t dxt_allowed_cpus;
static _Thread_local int dxt_cpus_initialized;
static _Thread_local int dxt_cpus_valid;
static const cpu_set_t *dxt_helper_cpus(const cpu_set_t *fallback)
{
    if (!dxt_cpus_initialized) {
        void_native_worker_affinity_begin();
        CPU_ZERO(&dxt_allowed_cpus);
        int error = sched_getaffinity(0, sizeof dxt_allowed_cpus, &dxt_allowed_cpus);
        void_native_worker_affinity_end();
        dxt_cpus_valid = !error && CPU_COUNT(&dxt_allowed_cpus) > 0;
        if (error) CPU_ZERO(&dxt_allowed_cpus);
        dxt_cpus_initialized = 1;
    }
    return dxt_cpus_valid ? &dxt_allowed_cpus : fallback;
}
static uint64_t dxt_mask_low(const cpu_set_t *cpus)
{
    uint64_t bits = 0;
    for (unsigned i = 0; i < 64 && i < CPU_SETSIZE; ++i)
        if (CPU_ISSET(i, cpus)) bits |= UINT64_C(1) << i;
    return bits;
}

#include "h5r_dxt_decode.h"
#define DXT_JOBS 8
#define DXT_BYTES (32u << 20)
struct h5r_dxt_job {
    uint8_t *source, *output;
    uint32_t width, height, pitch, next, pending;
    int conv, state;
    size_t bytes;
    uint64_t effective;
    cpu_set_t cpus;
};
static struct {
    pthread_mutex_t lock;
    pthread_cond_t work, done;
    pthread_t threads[2];
    unsigned workers;
    int quit;
    size_t bytes;
    h5r_dxt_job jobs[DXT_JOBS];
    uint64_t submitted, completed, limited, wide, pin_failures;
} dxt_pool = {.lock=PTHREAD_MUTEX_INITIALIZER,
              .work=PTHREAD_COND_INITIALIZER,.done=PTHREAD_COND_INITIALIZER};

static void *dxt_pool_worker(void *unused)
{
    (void)unused;
    pthread_setname_np(pthread_self(),"h5r-dxt");
    pthread_mutex_lock(&dxt_pool.lock);
    for (;;) {
        h5r_dxt_job *job = NULL;
        for (unsigned i=0; i<DXT_JOBS; ++i)
            if (dxt_pool.jobs[i].state == 2 && dxt_pool.jobs[i].next < 2) {
                job = &dxt_pool.jobs[i]; break;
            }
        if (!job) {
            if (dxt_pool.quit) break;
            pthread_cond_wait(&dxt_pool.work, &dxt_pool.lock);
            continue;
        }
        unsigned band = job->next++;
        uint32_t rows = (job->height + 3u) / 4u;
        uint32_t y = (rows * band / 2u) * 4u;
        uint32_t end = (rows * (band + 1u) / 2u) * 4u;
        if (end > job->height) end = job->height;
        pthread_mutex_unlock(&dxt_pool.lock);
        cpu_set_t actual;
        int error = sched_setaffinity(0, sizeof job->cpus, &job->cpus);
        int known = !sched_getaffinity(0,sizeof actual,&actual);
        int wide = known && !error && CPU_COUNT(&actual)>=2;
        uint64_t effective = known ? dxt_mask_low(&actual) : 0;
        dxt_decode_blocks(job->conv,job->source+(size_t)(y/4u)*job->pitch,
            job->width,end-y,job->pitch,job->output+(size_t)y*job->width*4u,4);
        pthread_mutex_lock(&dxt_pool.lock);
        job->effective |= effective;
        dxt_pool.wide += wide; dxt_pool.pin_failures += !wide;
        if (!--job->pending) {
            job->state = 3; ++dxt_pool.completed;
            pthread_cond_broadcast(&dxt_pool.done);
        }
    }
    pthread_mutex_unlock(&dxt_pool.lock);
    return NULL;
}

/* The producer never waits for space here. Failure/limits retain the existing
 * immutable ring payload and synchronous worker conversion. Copy only blocks;
 * helpers write disjoint block-row bands directly into the final RGBA image. */
h5r_dxt_job *h5r_dxt_submit(int conv, const uint8_t *src, uint32_t w, uint32_t h,
    uint32_t pitch, const cpu_set_t *creator)
{
    uint64_t pixels = (uint64_t)w*h;
    if (pixels < 64u*64u || pixels > 2048u*2048u || h<8 ||
        (conv!=CONV_DXT1 && conv!=CONV_DXT3 && conv!=CONV_DXT5)) return NULL;
    uint32_t row = ((w+3u)/4u)*(conv==CONV_DXT1?8u:16u), rows=(h+3u)/4u;
    if (pitch<row) return NULL;
    size_t compressed=(size_t)row*rows, output=(size_t)pixels*4u, bytes=compressed+output;
    const cpu_set_t *cpus=dxt_helper_cpus(creator);
    if (!cpus || CPU_COUNT(cpus)<2) return NULL;
    pthread_mutex_lock(&dxt_pool.lock);
    if (dxt_pool.quit) {pthread_mutex_unlock(&dxt_pool.lock);return NULL;}
    if (!dxt_pool.workers) {
        for (unsigned i=0;i<2;++i) {
            if (pthread_create(&dxt_pool.threads[dxt_pool.workers],NULL,dxt_pool_worker,NULL)) break;
            ++dxt_pool.workers;
        }
    }
    h5r_dxt_job *job=NULL;
    for(unsigned i=0;i<DXT_JOBS;++i) if(!dxt_pool.jobs[i].state) {job=&dxt_pool.jobs[i];break;}
    if (!dxt_pool.workers || !job || bytes>DXT_BYTES-dxt_pool.bytes) {
        ++dxt_pool.limited;pthread_mutex_unlock(&dxt_pool.lock);return NULL;
    }
    job->state=1;job->bytes=bytes;dxt_pool.bytes+=bytes;
    pthread_mutex_unlock(&dxt_pool.lock);
    uint8_t *blocks=malloc(compressed),*out=malloc(output);
    if (blocks && out) for(uint32_t y=0;y<rows;++y)
        memcpy(blocks+(size_t)y*row,src+(size_t)y*pitch,row);
    pthread_mutex_lock(&dxt_pool.lock);
    if (!blocks || !out) {
        free(blocks);free(out);job->state=0;dxt_pool.bytes-=bytes;
        pthread_mutex_unlock(&dxt_pool.lock);return NULL;
    }
    job->source=blocks;job->output=out;job->width=w;job->height=h;
    job->pitch=row;job->conv=conv;job->next=0;job->pending=2;job->cpus=*cpus;job->effective=0;
    job->state=2;++dxt_pool.submitted;
    pthread_cond_broadcast(&dxt_pool.work);
    pthread_mutex_unlock(&dxt_pool.lock);
    return job;
}
const void *h5r_dxt_wait(h5r_dxt_job *job)
{
    pthread_mutex_lock(&dxt_pool.lock);
    while(job->state!=3) pthread_cond_wait(&dxt_pool.done,&dxt_pool.lock);
    const void *out=job->output;
    pthread_mutex_unlock(&dxt_pool.lock);
    return out;
}
void h5r_dxt_release(h5r_dxt_job *job)
{
    pthread_mutex_lock(&dxt_pool.lock);
    free(job->source);free(job->output);dxt_pool.bytes-=job->bytes;job->state=0;
    uint64_t n=dxt_pool.completed;
    if(void_verbose && (n<=4 || !(n&(n-1))))
        void_log("[dxt-parallel] pool completed %llu submitted %llu workers %u wide bands %llu pin failures %llu limited %llu pending bytes %zu allowed %016llX effective %016llX",
            (unsigned long long)n,(unsigned long long)dxt_pool.submitted,dxt_pool.workers,
            (unsigned long long)dxt_pool.wide,(unsigned long long)dxt_pool.pin_failures,
            (unsigned long long)dxt_pool.limited,dxt_pool.bytes,
            (unsigned long long)dxt_mask_low(&job->cpus),(unsigned long long)job->effective);
    pthread_mutex_unlock(&dxt_pool.lock);
}
void h5r_dxt_stop(void)
{
    pthread_mutex_lock(&dxt_pool.lock);
    dxt_pool.quit=1;pthread_cond_broadcast(&dxt_pool.work);
    pthread_mutex_unlock(&dxt_pool.lock);
    for(unsigned i=0;i<dxt_pool.workers;++i) pthread_join(dxt_pool.threads[i],NULL);
    pthread_mutex_lock(&dxt_pool.lock);
    dxt_pool.workers=0;dxt_pool.quit=0;
    pthread_mutex_unlock(&dxt_pool.lock);
}
const void *h5r_dxt_convert(const d3d_format *f,const uint8_t *src,uint32_t w,
    uint32_t h,uint32_t pitch,void **owned,size_t *size,int target,const cpu_set_t *creator)
{
    h5r_dxt_job *job = !target && f->gl_bits==32 ? h5r_dxt_submit(f->conv,src,w,h,pitch,creator):NULL;
    if (!job) return d3d_format_convert(f,src,w,h,pitch,owned,size,target);
    const void *out=h5r_dxt_wait(job);
    *owned=(void *)out;*size=(size_t)w*h*4u;
    job->output=NULL;h5r_dxt_release(job);
    return out;
}
