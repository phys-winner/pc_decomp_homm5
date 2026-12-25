#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>

typedef struct { int depth, regs; unsigned machine_retain; } void_thread;
static _Thread_local void_thread self;
static _Thread_local void_thread *t_self;
static _Thread_local int t_machine_owned;
static pthread_mutex_t machine = PTHREAD_MUTEX_INITIALIZER;
static _Atomic unsigned releases;
static void machine_acquire(void) { assert(!t_machine_owned); assert(!pthread_mutex_lock(&machine)); t_machine_owned=1; }
static void machine_release(void) { assert(t_machine_owned); t_machine_owned=0; assert(!pthread_mutex_unlock(&machine)); atomic_fetch_add(&releases,1); }
static void void_regs_save(int *r) { (void)r; assert(t_machine_owned); }
static void void_regs_load(int *r) { (void)r; assert(t_machine_owned); }
static void void_fatal(const char *s) { fprintf(stderr,"%s\n",s);abort(); }
static void guest_enter(void) { self.depth=1;t_self=&self;machine_acquire(); }
static void guest_leave(void) { machine_release();self.depth=0; }
/* THREADS */
static uint64_t h5r_now_ns(void) { return 0; }
/* LEASE */

#define H5R_LOG(...) ((void)0)
#define BUFFER_PAGE_SIZE 4096u
enum { H5R_PAGED_LEAST = 16384 };
#define D3DLOCK_READONLY 0x10u
#define D3DLOCK_NOOVERWRITE 0x1000u
#define D3DLOCK_DISCARD 0x2000u
#define D3DUSAGE_DYNAMIC 0x200u
enum { D3D_OK, D3DERR_INVALIDCALL };
enum { H5R_WRITE_PLAIN, H5R_WRITE_DISCARD, H5R_WRITE_NOOVERWRITE };
typedef struct h5r_device h5r_device;
typedef struct h5r_buffer h5r_buffer;
enum { H5R_STAMP_PAGE = /* STAMP_PAGE */ };
typedef struct {
    void (*buffer_write)(h5r_device*,h5r_buffer*,uint32_t,uint32_t,const void*,int);
    void (*buffer_flush)(h5r_buffer*,uint32_t,uint32_t);
} backend;
struct h5r_device { const backend *be; unsigned frame,pool_discards; uint64_t upload_bytes,upload_pool; };
struct h5r_buffer {
    h5r_device *dev; void *backend;
    uint32_t size,usage,pool,format,shadow,dirty_lo,dirty_hi,page_count,dirty_page_count,stamp,*page_stamps;
    int index,locks,span_tracked,discard_pending,overwrite_pending;
    uint64_t *dirty_pages;
};
static unsigned char memory[4*1024*1024+64],gpu[4*1024*1024];
#define GPTR(p) (memory+(uint32_t)(p))
#define MEM32(p) (*(uint32_t*)GPTR(p))
static _Thread_local uint32_t args[5];
#define ARG(i) args[i]
#define THIS_ 1u
static h5r_buffer buffer;
static void *void_com_host(uint32_t p) { (void)p;return &buffer; }
#define BUF ((h5r_buffer*)void_com_host(THIS_))
#define COM_METHOD(c,n,argc) static uint32_t c##_##n(void)
static int h5r_pool_locking,h5r_pool_mode;
static void h5r_pool_uploaded(h5r_buffer*b,uint32_t at,uint32_t n) {(void)b;(void)at;(void)n;assert(t_machine_owned);}
void h5r_buffer_flush(h5r_buffer*,uint32_t,uint32_t);
void h5r_buffer_flush_retained(h5r_buffer*,uint32_t,uint32_t);
/* OBJECTS */
/* VK_FLUSH */

static unsigned loader_at,loader_size,loader_flags;
static int scenario,worker_mode,whole_copy,hook,renderer;
static _Atomic int start_loader,attempted,loader_done,first_half,continue_copy,request_ready,request_done,stop_worker;
typedef struct {const uint8_t *src;uint32_t at,n;int mode;} upload;
static upload request;
static unsigned discards,calls;
static int expect_retained;
static void lock_buffer(unsigned at,unsigned n,unsigned flags) {
    args[1]=at;args[2]=n;args[3]=4;args[4]=flags;assert(buf_Lock()==D3D_OK);
}
static void *loader(void *unused) {
    (void)unused;self.depth=1;t_self=&self;
    while(!atomic_load(&start_loader)) sched_yield();
    int error=pthread_mutex_trylock(&machine);
    assert(!error || error==EBUSY);
    if(!error)t_machine_owned=1;
    atomic_store(&attempted,1);
    if(error)machine_acquire();
    lock_buffer(loader_at,loader_size,loader_flags);
    if(!(loader_flags&D3DLOCK_READONLY))for(unsigned r=0;r<(scenario==8?32u:1u);++r)memset(GPTR(MEM32(4)),0x72,loader_size);
    assert(buf_Unlock()==D3D_OK);
    guest_leave();atomic_store(&loader_done,1);return NULL;
}
static void copy_upload(upload p,int interleave) {
    if(p.mode==H5R_WRITE_DISCARD){++discards;memset(gpu,0,sizeof gpu);}
    if(!interleave) {if(p.n)memcpy(gpu+p.at,p.src,p.n);return;}
    if(p.n)memcpy(gpu+p.at,p.src,p.n/2);
    atomic_store(&first_half,1);
    while(!atomic_load(&continue_copy))sched_yield();
    if(scenario==8){for(unsigned r=0;r<32;++r)memcpy(gpu+p.at,p.src,p.n);}
    else if(p.n)memcpy(gpu+p.at+p.n/2,p.src+p.n/2,p.n-p.n/2);
}
static void *submit_worker(void *unused) {
    (void)unused;
    for(;;) {
        while(!atomic_load(&request_ready)) {if(atomic_load(&stop_worker))return NULL;sched_yield();}
        upload p=request;atomic_store(&request_ready,0);
        copy_upload(p,1);atomic_store(&request_done,1);
    }
}
static void force_loader(void) {
    atomic_store(&start_loader,1);
    while(!atomic_load(&attempted))sched_yield();
    if(scenario!=8&&!t_machine_owned)while(!atomic_load(&loader_done))sched_yield();
}
static void sink_core(h5r_device*d,h5r_buffer*b,uint32_t at,uint32_t n,const void*src,int mode) {
    (void)d;++calls;
    if(expect_retained)assert(retained());
    if(renderer)assert(vk_producer_depth);
    if(whole_copy&&n){at=0;n=b->size;src=GPTR(b->shadow);}
    upload p={src,at,n,mode};
    if(!hook){copy_upload(p,0);return;}
    hook=0;
    /* A real driver/queue wait releases the machine inside buffer_write. */
    if(worker_mode){
        request=p;atomic_store(&request_ready,1);
        void_blocking_begin();
        while(!atomic_load(&first_half))sched_yield();
        force_loader();atomic_store(&continue_copy,1);
        while(!atomic_load(&request_done))sched_yield();
        void_blocking_end();
    }else{
        void_blocking_begin();
        if(mode==H5R_WRITE_DISCARD){++discards;memset(gpu,0,sizeof gpu);}
        if(n)memcpy(gpu+at,src,n/2);
        force_loader();
        if(n)memcpy(gpu+at+n/2,(const uint8_t*)src+n/2,n-n/2);
        void_blocking_end();
    }
}
static void sink(h5r_device*d,h5r_buffer*b,uint32_t at,uint32_t n,const void*src,int mode) {
    if(renderer){VKS_PRODUCER_SCOPE;sink_core(d,b,at,n,src,mode);}
    else sink_core(d,b,at,n,src,mode);
}
static void flush_all(void){h5r_buffer_flush(&buffer,0,buffer.size);}
static void *lease_owner(void*unused) {
    (void)unused;guest_enter();vk_producer_enter();
    unsigned before=atomic_load(&releases);
    atomic_store(&start_loader,1);void_blocking_begin();
    while(atomic_load(&releases)<before+2)sched_yield();
    void_blocking_end();lock_buffer(8192,4096,D3DLOCK_NOOVERWRITE);
    memset(GPTR(MEM32(4)),0x72,4096);assert(buf_Unlock()==D3D_OK);
    unsigned scope=0;vk_producer_leave(&scope);guest_leave();return NULL;
}
int main(int argc,char**argv) {
    assert(argc==4);scenario=atoi(argv[1]);renderer=atoi(argv[2]);worker_mode=atoi(argv[3])&1;
    backend be={sink,renderer?vks_buffer_flush:NULL};h5r_device dev={.be=&be};
    buffer=(h5r_buffer){.dev=&dev,.size=16384,.usage=D3DUSAGE_DYNAMIC,.shadow=64,.dirty_lo=UINT32_MAX,.index=atoi(argv[3])>>1};
    if(scenario==8)buffer.size=1u<<20;
    memset(GPTR(buffer.shadow),0x11,buffer.size);
    guest_enter();
    if(scenario==10){
        unsigned before=atomic_load(&releases);
        void_machine_retain_begin();void_machine_retain_begin();assert(retained()==2);
        void_blocking_begin();void_blocking_begin();void_blocking_end();void_blocking_end();
        assert(t_machine_owned&&atomic_load(&releases)==before);
        void_machine_retain_end();assert(retained()==1);
        void_blocking_begin();void_blocking_end();assert(t_machine_owned);
        void_machine_retain_end();assert(!retained());
        void_blocking_begin();assert(!t_machine_owned);void_blocking_end();assert(t_machine_owned);
        assert(atomic_load(&releases)==before+1);guest_leave();puts("PASS nested retain and ordinary blocking restored");return 0;
    }
    if(scenario==9){
        buffer.usage=0;
        lock_buffer(0,4096,0);assert(buf_Unlock()==D3D_OK);assert(calls==1);
        assert(!memcmp(gpu,GPTR(buffer.shadow),4096));
        lock_buffer(0,4096,D3DLOCK_READONLY);assert(buf_Unlock()==D3D_OK);assert(calls==1);
        for(unsigned i=0;i<1000;++i)flush_all();assert(calls==1);
        assert(!retained());guest_leave();puts("PASS static Unlock and clean/READONLY fast paths");return 0;
    }
    if(scenario==1||scenario==3){buffer_pages_start(&buffer);h5r_buffer_mark(&buffer,0,buffer.size);flush_all();}
    lock_buffer(0,scenario==8?buffer.size:4096,scenario==3?D3DLOCK_DISCARD:0);assert(buf_Unlock()==D3D_OK);
    loader_at=(scenario==1||scenario==2||scenario==4||scenario==5||scenario==8)?0:8192;
    loader_size=(scenario==4||scenario==8)?buffer.size:4096;
    loader_flags=scenario==3?D3DLOCK_DISCARD:scenario==4?D3DLOCK_NOOVERWRITE:scenario==5?D3DLOCK_READONLY:scenario==0?D3DLOCK_NOOVERWRITE:0;
    whole_copy=scenario==6;
    if(scenario==6){loader_at=8192;loader_size=4096;}
    pthread_t lt,wt;
    if(scenario==7){
        assert(renderer);guest_leave();assert(!pthread_create(&lt,NULL,lease_owner,NULL));
        while(!atomic_load(&start_loader))sched_yield();
        guest_enter();flush_all();guest_leave();assert(!pthread_join(lt,NULL));guest_enter();flush_all();
        assert(!memcmp(gpu+8192,GPTR(buffer.shadow)+8192,4096));
    }else{
        assert(!pthread_create(&lt,NULL,loader,NULL));
        if(worker_mode)assert(!pthread_create(&wt,NULL,submit_worker,NULL));
        hook=1;h5r_buffer_flush(&buffer,0,scenario==3?4096:buffer.size);
        /* Concurrent byte rewrites may tear; pending marks must survive. */
        guest_leave();assert(!pthread_join(lt,NULL));guest_enter();
        if(scenario!=5)assert(buffer.dirty_lo<buffer.dirty_hi);
        if(scenario==3)assert(buffer.discard_pending||discards==2);
        flush_all();assert(!memcmp(gpu+loader_at,GPTR(buffer.shadow)+loader_at,loader_size));
        if(worker_mode){atomic_store(&stop_worker,1);assert(!pthread_join(wt,NULL));}
    }
    assert(!buffer.dirty_page_count&&buffer.dirty_lo==UINT32_MAX&&!buffer.dirty_hi);
    assert(!buffer.discard_pending&&!buffer.overwrite_pending);
    /* BALANCE */
    guest_leave();free(buffer.dirty_pages);
    printf("PASS scenario %d renderer %d worker %d\n",scenario,renderer,worker_mode);return 0;
}
