"""Run bounded parallel conversion against the original decoder using real threads."""
import re
import unittest
from test_static_tls import ROOT, compile_probe

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <process.h>
typedef unsigned GLenum;
typedef int GLint;
typedef struct {unsigned count;uint64_t bits;} cpu_set_t;
#define CPU_COUNT(p) ((p)->count)
#define CPU_ZERO(p) memset((p),0,sizeof *(p))
#define CPU_SETSIZE 64
#define CPU_ISSET(i,p) (((p)->bits >> (i)) & 1u)
static __declspec(thread) cpu_set_t current_mask={1,0x80},saved_mask;
static unsigned permitted_count,allowed_override,scopes;
static int void_verbose=1,logs;
static void void_log(const char *text,...) {assert(strstr(text,"[dxt-parallel]"));++logs;}
static void void_native_worker_affinity_begin(void) {
    saved_mask=current_mask;current_mask=(cpu_set_t){permitted_count,(UINT64_C(1)<<permitted_count)-1};++scopes;
}
static void void_native_worker_affinity_end(void) {current_mask=saved_mask;}
static int sched_getaffinity(int pid,size_t size,cpu_set_t *cpus) {
    assert(!pid && size==sizeof *cpus);*cpus=current_mask;return 0;
}
static volatile LONG pins, allocations, live;
static LONG fail_at;
static int fail_create,creates;
static int sched_setaffinity(int pid, size_t size, const cpu_set_t *cpus)
{ assert(!pid && size==sizeof *cpus && cpus->count>=2);current_mask=*cpus;InterlockedIncrement(&pins); return 0; }
typedef SRWLOCK pthread_mutex_t;
typedef CONDITION_VARIABLE pthread_cond_t;
#define PTHREAD_MUTEX_INITIALIZER SRWLOCK_INIT
#define PTHREAD_COND_INITIALIZER CONDITION_VARIABLE_INIT
static int pthread_mutex_lock(pthread_mutex_t *p){AcquireSRWLockExclusive(p);return 0;}
static int pthread_mutex_unlock(pthread_mutex_t *p){ReleaseSRWLockExclusive(p);return 0;}
static int pthread_cond_wait(pthread_cond_t *c,pthread_mutex_t *m){assert(SleepConditionVariableSRW(c,m,INFINITE,0));return 0;}
static int pthread_cond_broadcast(pthread_cond_t *c){WakeAllConditionVariable(c);return 0;}
static int pthread_setname_np(HANDLE t,const char *name){(void)t;assert(!strcmp(name,"h5r-dxt"));return 0;}
static HANDLE pthread_self(void){return GetCurrentThread();}
typedef HANDLE pthread_t;
typedef struct { void *(*fn)(void *); void *arg; } start_args;
static unsigned __stdcall start_thread(void *arg) {
    start_args start=*(start_args *)arg; free(arg); start.fn(start.arg); return 0;
}
static int pthread_create(pthread_t *thread, const void *attr, void *(*fn)(void *), void *arg) {
    (void)attr; if(fail_create) return 1;
    ++creates;start_args *start=malloc(sizeof *start); assert(start); *start=(start_args){fn,arg};
    *thread=(HANDLE)_beginthreadex(NULL,0,start_thread,start,0,NULL);
    assert(*thread); return 0;
}
static int pthread_join(pthread_t thread, void *result) {
    (void)result; assert(WaitForSingleObject(thread,INFINITE)==WAIT_OBJECT_0);
    assert(CloseHandle(thread)); return 0;
}
static void *guarded_malloc(size_t size) {
    LONG index=InterlockedIncrement(&allocations);
    if(index==fail_at) return NULL;
    uint8_t *p=malloc(size+64); assert(p);
    memset(p,0xA7,size+64); memcpy(p,&size,sizeof size); InterlockedIncrement(&live); return p+32;
}
static void guarded_free(void *pointer) {
    if(!pointer) return;
    uint8_t *p=(uint8_t *)pointer-32; size_t size; memcpy(&size,p,sizeof size);
    for(size_t i=sizeof size;i<32;++i) assert(p[i]==0xA7);
    for(size_t i=0;i<32;++i) assert(p[size+32+i]==0xA7);
    free(p); InterlockedDecrement(&live);
}
#define malloc guarded_malloc
#define free guarded_free
#include "formats.h"
#include "decoder.h"
#include "pool_api.h"
#include "pool_decoder.h"
#include "parallel.h"
static void compare(int conv, uint32_t width, uint32_t height, unsigned cpus, int fail, int threads_fail) {
    fail_at=0; fail_create=0; allocations=0; pins=0;
    permitted_count=allowed_override?allowed_override:cpus;scopes=0;dxt_cpus_initialized=0;
    current_mask=(cpu_set_t){1,0x80};
    cpu_set_t creator={cpus,cpus==1?UINT64_C(0x80):(UINT64_C(1)<<cpus)-1};
    d3d_format fmt={0};fmt.conv=conv;fmt.gl_bits=32;
    uint32_t pitch=((width+3)/4)*(conv==CONV_DXT1?8:16)+32;
    uint8_t *src=malloc((size_t)pitch*((height+3)/4));assert(src);
    uint32_t rng=0x12345678;
    for(size_t i=0;i<(size_t)pitch*((height+3)/4);++i) { rng=rng*1664525u+1013904223u;src[i]=(uint8_t)(rng>>24); }
    void *expected=NULL,*owned=NULL; size_t expected_size=0,size=0;
    const void *reference=d3d_format_convert(&fmt,src,width,height,pitch,&expected,&expected_size,0);
    assert(reference);
    allocations=0;fail_at=fail;fail_create=threads_fail;
    const void *output=h5r_dxt_convert(&fmt,src,width,height,pitch,&owned,&size,0,&creator);
    assert(output && owned && size==expected_size && !memcmp(output,reference,size));
    h5r_dxt_stop();
    if(permitted_count==1 || (uint64_t)width*height<64u*64u || threads_fail) assert(!pins);
    assert(current_mask.bits==0x80 && creator.bits==(cpus==1?UINT64_C(0x80):(UINT64_C(1)<<cpus)-1));
    if((uint64_t)width*height>=64u*64u) {
        assert(scopes==1);
        (void)dxt_helper_cpus(&creator);assert(scopes==1); /* one probe per render worker */
    }
    if(allowed_override>=2 && !threads_fail)assert(pins==2 && logs && dxt_allowed_cpus.bits==0xFF);
    free(expected);free(owned);free(src);assert(!live);
}
int main(void) {
    const uint32_t widths[]={1,3,4,17,256,257,513,1024};
    const uint32_t heights[]={1,7,4,15,256,259,257,1024};
    for(int conv=CONV_DXT1;conv<=CONV_DXT5;++conv)
        for(unsigned i=0;i<sizeof widths/sizeof *widths;++i)
            for(unsigned cpus=1;cpus<=3;++cpus) compare(conv,widths[i],heights[i],cpus,0,0);
    for(int fail=1;fail<=5;++fail) compare(CONV_DXT5,513,257,3,fail,0);
    compare(CONV_DXT1,513,257,3,0,1);
    allowed_override=8;compare(CONV_DXT5,513,257,1,0,0); /* creator CPU7/0x80, helper allowance 0xFF */
    allowed_override=1;compare(CONV_DXT5,513,257,3,0,0); /* narrowed cpuset overrides a stale wide creator */
    allowed_override=8;permitted_count=8;dxt_cpus_initialized=0;fail_at=0;fail_create=0;
    cpu_set_t creator={1,0x80};uint8_t *src=malloc(1024u*1024u);memset(src,0x71,1024u*1024u);
    h5r_dxt_job *jobs[DXT_JOBS];unsigned count=0;int before=creates;
    while(count<DXT_JOBS && (jobs[count]=h5r_dxt_submit(CONV_DXT5,src,1024,1024,4096,&creator)))++count;
    assert(count==6 && dxt_pool.bytes<=DXT_BYTES && creates==before+2);
    assert(!h5r_dxt_submit(CONV_DXT5,src,1024,1024,4096,&creator));
    memset(src,0xFF,1024u*1024u); /* all jobs must own their input */
    d3d_format f={0};f.conv=CONV_DXT5;f.gl_bits=32;void *reference;size_t n;
    memset(src,0x71,1024u*1024u);d3d_format_convert(&f,src,1024,1024,4096,&reference,&n,0);
    for(unsigned i=count;i-->0;){assert(!memcmp(h5r_dxt_wait(jobs[i]),reference,n));h5r_dxt_release(jobs[i]);}
    for(unsigned i=0;i<20;++i){h5r_dxt_job *j=h5r_dxt_submit(CONV_DXT5,src,256,256,1024,&creator);assert(j);h5r_dxt_wait(j);h5r_dxt_release(j);}
    for(unsigned i=0;i<DXT_JOBS;++i){jobs[i]=h5r_dxt_submit(CONV_DXT1,src,256,256,1024,&creator);assert(jobs[i]);}
    assert(!h5r_dxt_submit(CONV_DXT1,src,256,256,1024,&creator)); /* slot cap independent of byte cap */
    for(unsigned i=0;i<DXT_JOBS;++i){h5r_dxt_wait(jobs[i]);h5r_dxt_release(jobs[i]);}
    assert(creates==before+2 && !dxt_pool.bytes);free(reference);free(src);h5r_dxt_stop();assert(!live);
    puts("PASS persistent pool: byte identity, private input, 32 MiB saturation, output lifetime, worker reuse, stop/restart");
    puts("PASS parallel DXT: real threads, exact DXT1/3/5, guards, OOM/thread failures; creator 0x80 preserved, separate helper mask 0xFF, two helpers, cached scope probe");
    return 0;
}
'''


class DxtParallelTest(unittest.TestCase):
    def test_exact_decoder_and_bounded_threading(self):
        internal = (ROOT / "android/host/d3d9_internal.h").read_text()
        declarations = re.search(r'enum \{\n    CONV_NONE.*?} d3d_format;', internal, re.S)[0]
        fmt = (ROOT / "android/host/d3d9_format.c").read_text()
        decoder = fmt[fmt.index("uint32_t d3d_format_pitch("):]
        copied = fmt[fmt.index("static void rgb565("):fmt.index("static uint16_t to_rgb5a1")]
        for name in ("rgb565","decode_color_block","decode_alpha_block"):
            copied=copied.replace(name,"h5r_"+name)
        copied=copied.replace("decode_blocks(","dxt_decode_blocks(")
        self.assertEqual((ROOT/"android/render/h5r_dxt_decode.h").read_text().split("\n",1)[1],copied)
        parallel = (ROOT / "android/render/h5r_dxt_parallel.c").read_text()
        parallel = re.sub(r'^#include .*\n', '', parallel, flags=re.M)
        compile_probe("dxt_parallel", HARNESS,
                      {"formats.h": declarations, "decoder.h": decoder, "parallel.h": parallel,
                       "pool_api.h": re.sub(r'^#include .*\n','',(ROOT / "android/render/h5r_dxt_parallel.h").read_text(),flags=re.M),
                       "pool_decoder.h": (ROOT / "android/render/h5r_dxt_decode.h").read_text()}, ["/O2"])

    def test_only_immutable_queue_uses_parallel_converter(self):
        gl = (ROOT / "android/render/h5r_gles.c").read_text()
        hook = gl[gl.index('#include "h5r_dxt_parallel.h"'):gl.index('#undef d3d_format_convert')]
        self.assertIn('&h5q_creator_mask', hook)
        self.assertIn('#include "h5r_gles_submit.h"', hook)


if __name__ == "__main__":
    unittest.main()
