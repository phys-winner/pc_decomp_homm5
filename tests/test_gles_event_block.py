"""Execute blocking observation, cancellation, capacity and guest-yield lifetimes."""
import re
import unittest
from test_static_tls import ROOT, compile_probe
from test_fmod_stream import COMPILER
from test_gles_gpuwait import fixture
from test_d3d_lifecycle import function


def base():
    s = fixture('test_gles_async_resources.py', 'test_worker_lifetimes_and_fallback')
    return s[:s.index('int main(void) {')].replace('#include "wrapper.h"', '')


def headers():
    return {'async.h': (ROOT / 'android/render/h5r_gles_async.h').read_text(encoding='utf8'),
            'h5r_geometry.h': (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf8')}


class EventBlockTest(unittest.TestCase):
    def test_unarmed_handover_wait_and_absolute_deadline(self):
        gl = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        obj = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
        b = base().replace('#include <stdio.h>', '#include <stdio.h>\n#include <time.h>\n#include <errno.h>')
        b = b.replace('static void h5q_event_signal(void) {}\nstatic uint64_t h5q_event_idle_timeout(unsigned geometry) {(void)geometry;return 500000;}', 'static int h5q_batch;')
        timer = r'''
static uint64_t clock_ns,entry_deadline;
static unsigned mode,ticks,entries,condition_waits,notifications,sleeps;
static int owned=1,locked,h5q_lock,h5q_to_game,h5q_game_clock;
static int clock_gettime(int clock,struct timespec *t) {
    (void)clock;t->tv_sec=(time_t)(clock_ns/1000000000);t->tv_nsec=(long)(clock_ns%1000000000);return 0;
}
static int pthread_mutex_lock(int *m) {assert(m==&h5q_lock && !locked);locked=1;return 0;}
static int pthread_mutex_unlock(int *m) {assert(m==&h5q_lock && locked);locked=0;return 0;}
static int pthread_cond_broadcast(int *c) {assert(c==&h5q_to_game && locked);++notifications;return 0;}
static int pthread_cond_timedwait(int *c,int *m,const struct timespec *deadline);
#include "event_wait.h"
'''
        b = b.replace('#include "async.h"', timer + '\n#include "async.h"')
        code = r'''
typedef struct {int id;} backend;
static const backend h5r_gles_backend={1};
typedef struct {const backend *be;uint64_t query_wait_ns;} device;
typedef device h5r_device;
typedef struct {unsigned type;device *dev;void *backend;unsigned polls;} h5r_query;
typedef struct {h5q_event *event;} gl_query;
typedef struct {void *event;uint64_t generation;} h5r_query_wait;
#define S_FALSE_D3D 1
static h5q_event *target;
static uint64_t void_perf_now_ns(void) {return clock_ns;}
static void void_blocking_begin(void) {assert(owned);owned=0;++entries;entry_deadline=clock_ns+1000000;}
static void void_blocking_end(void) {assert(!owned);owned=1;}
static int nanosleep(const struct timespec *d,struct timespec *r) {
    (void)r;assert(!owned && d->tv_nsec==50000);++sleeps;clock_ns+=50000;return 0;
}
#include "prepare.h"
#include "query_wait.h"
#include "pending.h"
static int pthread_cond_timedwait(int *c,int *m,const struct timespec *deadline) {
    assert(!owned && c==&h5q_to_game && locked);
    uint64_t end=(uint64_t)deadline->tv_sec*1000000000+(uint64_t)deadline->tv_nsec;
    assert(end==entry_deadline); /* Spurious wakes must not extend the same deadline. */
    ++condition_waits;pthread_mutex_unlock(m);++ticks;
    if(mode==0) {
        clock_ns=end;
        if(clock_ns>=4000000) {timeout=0;drain();} /* delayed real poll callback */
    } else {
        clock_ns+=250000;
        if(ticks==1) {
            if(mode==1) drain(); /* timeout poll arms; no arming notification */
            if(mode==2) step(); /* queued Issue hits actual 128-watch capacity */
            if(mode==3 || mode==4) {
                owned=1;h5q_event_issue(target);owned=0;drain();
            }
            if(mode==5) {timeout=0;step();} /* completion directly at Issue */
            if(mode==6) {wait_failed=no_context=1;step();} /* failure at Issue */
            if(mode==7 || mode==8) {
                if(mode==7) {void *p=h5q_begin(h5q_device_reset_worker,0);h5q_end(p,0);}
                else h5q_async_cleanup();
                drain();
            }
        }
        if(mode==1 && ticks==2) {
            assert(!notifications);timeout=0;worker=1;h5q_background_poll();worker=0;
        }
    }
    pthread_mutex_lock(m);
    return clock_ns>=end ? ETIMEDOUT : 0;
}
int main(void) {
    h5q_event_block_enabled=1;
    device d={&h5r_gles_backend,0};gl_query g={0};h5r_query q={8,&d,&g,8};
    for(mode=0;mode<=8;++mode) {
        h5q_event *full[128];timeout=1;wait_failed=no_context=0;
        if(mode==2) {
            for(unsigned i=0;i<128;++i) {full[i]=h5q_event_new();h5q_event_issue(full[i]);}
            drain();assert(h5q_event_watch_count==128);
        }
        target=h5q_event_new();g.event=target;h5q_event_issue(target);
        if(mode!=2 && mode!=5 && mode!=6)drain();
        assert(!h5q_event_ready(target));
        if(mode==3)drain(); /* initially armed, then cancelled */
        clock_ns=entry_deadline=0;ticks=entries=condition_waits=notifications=sleeps=0;q.polls=8;
        if(mode==0) {
            unsigned polls=0;
            while(!h5q_event_ready(target)) {
                assert(++polls<=5);assert(pending(&q,1)==1);
            }
            assert(clock_ns==4000000 && entries==4 && condition_waits==4 && !sleeps);
            assert(entries<=(unsigned)((clock_ns+999999)/1000000)+1 && notifications==1);
        } else {
            assert(pending(&q,1)==1);
            assert(entries==1 && condition_waits>=1 && !sleeps);
            if(mode==1)assert(clock_ns==500000 && ticks==2 && notifications==1 && h5q_event_ready(target));
            if(mode==2) {
                assert(clock_ns==250000 && notifications && atomic_load(&target->watch_refused_generation)==1);
                assert(pending(&q,1)==1 && sleeps==1 && condition_waits==1);
                h5q_event_destroy(full[0]);full[0]=NULL;drain();
                assert(!h5q_event_ready(target));drain();
                assert(atomic_load(&target->watch_generation)==1 && !atomic_load(&target->watch_refused_generation));
                h5r_query_wait restored;
                assert(h5r_gles_query_wait_prepare(&q,&restored) && restored.event==target);
                h5q_event_release(restored.event);
            }
            if(mode==3)assert(clock_ns==250000 && ticks==1 && notifications && target->issued==2);
            if(mode==4)assert(clock_ns==1000000 && ticks==4 && target->issued==2 && !atomic_load(&target->completed));
            if(mode==5)assert(clock_ns==250000 && notifications==1 && atomic_load(&target->completed)==1);
            if(mode>=6)assert(clock_ns==250000 && notifications && atomic_load(&target->failed)==1 && !atomic_load(&target->completed));
        }
        assert(!locked && !h5q_event_waiting && owned);
        wait_failed=no_context=0;h5q_event_destroy(target);
        if(mode==2)for(unsigned i=0;i<128;++i)if(full[i])h5q_event_destroy(full[i]);
        drain();assert(!h5q_event_watch_count && fences==deleted_sync);
    }
    puts("PASS actual prepare/pending/condition/worker callbacks: delayed unarmed poll uses four 1-ms wait entries over 4 ms; arm/complete, refusal/backoff, observed cancellation, unarmed reissue deadline, direct Issue completion/failure, reset/cleanup publication wakes");
}
'''
        hd = headers()
        hd['event_wait.h'] = (ROOT / 'android/render/h5r_gles_event_wait.h').read_text(encoding='utf8')
        hd['prepare.h'] = function(gl, 'int h5r_gles_query_wait_prepare(')
        hd['query_wait.h'] = function(gl, 'void h5r_gles_query_wait(')
        hd['pending.h'] = function(obj, 'static uint32_t pending(')
        compile_probe('gles_block_unarmed_handover', b + code, hd, compiler_override=COMPILER,
                      extra_flags=('/clang:-Wno-unused-parameter', '/clang:-Wno-unused-function'))

    def test_overlapping_waiter_registration(self):
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <errno.h>
#define memory_order_acquire __ATOMIC_ACQUIRE
#define atomic_load_explicit __c11_atomic_load
static int h5q_lock,h5q_to_game,h5q_game_clock,locked;
static unsigned phase,broadcasts;
static _Atomic uint64_t completed[2],failed[2],armed[2],refused[2];
static int clock_gettime(int clock,struct timespec *t) {(void)clock;t->tv_sec=1;t->tv_nsec=0;return 0;}
static int pthread_mutex_lock(int *m) {assert(m==&h5q_lock && !locked);locked=1;return 0;}
static int pthread_mutex_unlock(int *m) {assert(m==&h5q_lock && locked);locked=0;return 0;}
static int pthread_cond_broadcast(int *c) {assert(c==&h5q_to_game && locked);++broadcasts;return 0;}
static int pthread_cond_timedwait(int *c,int *m,const struct timespec *deadline);
#include "wait.h"
static int pthread_cond_timedwait(int *c,int *m,const struct timespec *deadline) {
    assert(c==&h5q_to_game && deadline->tv_sec==1 && deadline->tv_nsec==1000000);
    pthread_mutex_unlock(m);
    if(!phase) {
        phase=1;assert(h5q_event_waiting==1);
        /* A remains registered while B registers, wakes and unregisters. */
        h5q_event_wait_status(&completed[1],&failed[1],&armed[1],&refused[1],1);
        assert(h5q_event_waiting==1);
        __c11_atomic_store(&completed[0],1,__ATOMIC_RELEASE);h5q_event_signal();
        assert(broadcasts==1);
    } else {
        assert(phase==1 && h5q_event_waiting==2);phase=2;
        __c11_atomic_store(&completed[1],1,__ATOMIC_RELEASE);
    }
    pthread_mutex_lock(m);return 0;
}
int main(void) {
    __c11_atomic_store(&armed[0],1,__ATOMIC_RELEASE);
    __c11_atomic_store(&armed[1],1,__ATOMIC_RELEASE);
    h5q_event_wait_status(&completed[0],&failed[0],&armed[0],&refused[0],1);
    assert(phase==2 && !h5q_event_waiting && !locked);
    puts("PASS overlapping guest waits: one waiter leaving preserves notification for the other; requested deadline remains 1 ms");
}
'''
        compile_probe('gles_block_multiwaiter', code,
                      {'wait.h': 'static int h5q_batch;\n' + (ROOT / 'android/render/h5r_gles_event_wait.h').read_text(encoding='utf8')},
                      compiler_override=COMPILER, extra_flags=('/clang:-Wno-unused-function',))

    def test_worker_progress_sync_ring_pressure_and_shutdown_during_wait(self):
        queue = (ROOT / 'android/render/h5r_gles_submit.h').read_text(encoding='utf8')
        b = base().replace('#include <stdio.h>', '#include <stdio.h>\n#include <time.h>\n#include <errno.h>\n#include <windows.h>\n#include <process.h>')
        b = b.replace('static void h5q_event_signal(void) {}\nstatic uint64_t h5q_event_idle_timeout(unsigned geometry) {(void)geometry;return 500000;}', 'static int h5q_batch;')
        b = b.replace('static _Atomic uint64_t h5q_head;\nstatic _Atomic int h5q_quit;\n', '')
        b = b.replace('if(wait_failed)return GL_WAIT_FAILED;', '''if(ns) {
        assert(ns==500000);
        if(atomic_exchange_explicit(&driver_gate,0,memory_order_acq_rel)) {
            SetEvent(inside_driver);assert(WaitForSingleObject(leave_driver,2000)==WAIT_OBJECT_0);
        } else Sleep(1);
    } if(wait_failed)return GL_WAIT_FAILED;''')
        b = b.replace('return timeout && !ns ?', 'return timeout ?')
        b = b.replace('static int no_context, wait_failed, finish_error, no_fence;', '''static HANDLE inside_driver,leave_driver;
static _Atomic int driver_gate;
static int no_context, wait_failed, finish_error, no_fence;''')
        helpers = r'''
typedef int cpu_set_t;
typedef CONDITION_VARIABLE pthread_cond_t;
static int h5r_split_on;
static cpu_set_t h5r_split_worker,h5q_worker_cpus,h5q_creator_mask;
#define CPU_ZERO(p) (*(p)=0)
static int sched_getaffinity(int t,size_t n,cpu_set_t *p) {(void)t;(void)n;*p=1;return 0;}
static int sched_setaffinity(int t,size_t n,const cpu_set_t *p) {(void)t;(void)n;(void)p;return 0;}
static void gles_pin_submit(void *p) {(void)p;}
static void h5q_reassert_worker(void) {}
static void h5q_reassert_game(int force) {(void)force;}
static int h5q_yield_budget(void) {return 0;}
static void void_guest_affinity_changed(void) {}
static void h5q_affinity_reset(void) {}
static void h5r_dxt_stop(void) {}
static void h5q_retire_open_swap(void) {}
static HANDLE pthread_self(void) {return GetCurrentThread();}
static int pthread_setname_np(HANDLE t,const char *n) {(void)t;(void)n;return 0;}
static int pthread_join(HANDLE t,void **result) {(void)result;assert(WaitForSingleObject(t,2000)==WAIT_OBJECT_0);CloseHandle(t);return 0;}
static CRITICAL_SECTION h5q_lock;
static CONDITION_VARIABLE h5q_to_game,h5q_to_worker;
static int h5q_game_clock,h5q_idle_clock;
static int pthread_mutex_lock(CRITICAL_SECTION *m) {EnterCriticalSection(m);return 0;}
static int pthread_mutex_unlock(CRITICAL_SECTION *m) {LeaveCriticalSection(m);return 0;}
static int pthread_cond_broadcast(CONDITION_VARIABLE *c) {WakeAllConditionVariable(c);return 0;}
static int pthread_cond_wait(CONDITION_VARIABLE *c,CRITICAL_SECTION *m) {assert(SleepConditionVariableCS(c,m,INFINITE));return 0;}
static int clock_gettime(int clock,struct timespec *t) {(void)clock;timespec_get(t,TIME_UTC);return 0;}
static int pthread_cond_timedwait(CONDITION_VARIABLE *c,CRITICAL_SECTION *m,const struct timespec *deadline) {
    (void)deadline;return SleepConditionVariableCS(c,m,1)?0:ETIMEDOUT;
}
static int owned=1;
static int void_machine_is_owned(void) {return owned;}
static void void_blocking_begin(void) {assert(owned);owned=0;}
static void void_blocking_end(void) {assert(!owned);owned=1;}
#define H5Q_BYTES 4096u
typedef struct h5q_record {uint32_t size,unused;void (*run)(void *);} h5q_record;
static uint8_t *h5q_ring;
static uint64_t h5q_written,h5q_stat_replies,h5q_stat_reply_ns,h5q_stat_present_ns;
static _Atomic uint64_t h5q_head,h5q_tail,h5q_stat_busy_ns;
static _Atomic int h5q_quit,h5q_sleeping,h5q_waiting;
static unsigned h5q_unpublished,h5q_held;
static int h5q_batch;
static uint64_t h5q_held_from;
enum { H5Q_PUBLISH = 48, H5Q_BATCH = 512, H5Q_BATCH_BYTES = 64u << 10 };
static HANDLE h5q_thread;
static uint64_t h5q_now_ns(void);
static _Atomic int h5q_clock_each;
#include "core.h"
'''
        start = b.index('typedef struct { void (*run)(void *); void *data; } record;')
        end = b.index('typedef struct { GLsizei n; GLuint *textures; } h5q_args_glGenTextures;', start)
        b = b[:start] + helpers + b[end:]
        b = b.replace('#include "async.h"', '#include "event_wait.h"\n#include "async.h"')
        code = r'''
#include "worker.h"
#include "stop.h"
static _Atomic unsigned executed;
static void command(void *p) {(void)p;__c11_atomic_fetch_add(&executed,1,__ATOMIC_RELAXED);}
static unsigned __stdcall worker_entry(void *p) {h5q_worker(p);return 0;}
/* A new worker finds 1 + `count` commands in the queue at once: how often it reads the clock, and the busy time it
 * leaves, the 20 ms of the first command by the fixture's clock (the figure of the log). */
static _Atomic uint64_t all_queued;
static void first_command(void *p) {(void)p;while(atomic_load(&h5q_head)<atomic_load(&all_queued))SwitchToThread();geometry_clock+=20000000;geometry_clock_reads=0;}
static unsigned clock_run(int each,unsigned count) {
    h5q_ring=calloc(1,H5Q_BYTES);assert(h5q_ring && !h5q_active);
    h5q_written=0;h5q_unpublished=0;atomic_store(&h5q_head,0);atomic_store(&h5q_tail,0);atomic_store(&h5q_quit,0);
    atomic_store(&h5q_stat_busy_ns,0);atomic_store(&executed,0);atomic_store(&h5q_clock_each,each);
    atomic_store(&all_queued,(uint64_t)(count+1)*sizeof(h5q_record));
    h5q_thread=(HANDLE)_beginthreadex(NULL,0,worker_entry,NULL,0,NULL);assert(h5q_thread);h5q_active=1;
    void *p=h5q_begin(first_command,0);h5q_end(p,0);
    for(unsigned i=0;i<count;++i) {p=h5q_begin(command,0);h5q_end(p,i+1==count);}
    assert(atomic_load(&executed)==count);
    h5q_stop();                                     /* joins the worker: its counts are final */
    uint64_t busy=atomic_load(&h5q_stat_busy_ns);if(busy!=20000000ull){printf("FAIL busy %llu ns, marker %d\n",(unsigned long long)busy,each);exit(1);}
    return geometry_clock_reads;
}
static unsigned __stdcall release_on_reply_wait(void *p) {
    (void)p;ULONGLONG until=GetTickCount64()+2000;
    while(!atomic_load(&h5q_waiting)) {assert(GetTickCount64()<until);SwitchToThread();}
    SetEvent(leave_driver);return 0;
}
static HANDLE arm_gate(void) {
    ResetEvent(inside_driver);ResetEvent(leave_driver);atomic_store(&driver_gate,1);
    assert(WaitForSingleObject(inside_driver,2000)==WAIT_OBJECT_0);
    return (HANDLE)_beginthreadex(NULL,0,release_on_reply_wait,NULL,0,NULL);
}
static void join_helper(HANDLE t) {assert(WaitForSingleObject(t,2000)==WAIT_OBJECT_0);CloseHandle(t);}
int main(void) {
    InitializeCriticalSection(&h5q_lock);InitializeConditionVariable(&h5q_to_game);InitializeConditionVariable(&h5q_to_worker);
    inside_driver=CreateEvent(NULL,TRUE,FALSE,NULL);leave_driver=CreateEvent(NULL,TRUE,FALSE,NULL);assert(inside_driver&&leave_driver);
    h5q_ring=calloc(1,H5Q_BYTES);assert(h5q_ring);worker=1;timeout=1;h5q_event_block_enabled=1;
    h5q_event *e=h5q_event_new();h5q_event_issue(e);assert(!h5q_event_ready(e));
    h5q_thread=(HANDLE)_beginthreadex(NULL,0,worker_entry,NULL,0,NULL);assert(h5q_thread);
    HANDLE helper=arm_gate();
    void *p=h5q_begin(command,0);h5q_end(p,1);join_helper(helper);
    assert(atomic_load(&executed)==1 && h5q_stat_replies>=1 && owned);
    helper=arm_gate();
    p=h5q_begin(command,3000);h5q_end(p,0);
    uint64_t replies_before=h5q_stat_replies;
    p=h5q_begin(command,3000); /* real ring-pressure wait publishes the first record */
    assert(h5q_stat_replies>replies_before);h5q_end(p,1);join_helper(helper);
    assert(atomic_load(&executed)==3 && owned && !atomic_load(&e->completed));
    helper=arm_gate();h5q_async_cleanup();h5q_stop();join_helper(helper);
    assert(!h5q_active && !h5q_ring && !e->sync && atomic_load(&e->failed)==e->issued && !h5q_event_watch_count);
    h5q_event_destroy(e);assert(fences==deleted_sync);
    unsigned rare=clock_run(0,200),each=clock_run(1,200);
    if(rare>20 || each<200) {printf("FAIL clock reads for 201 commands: %u, marker %u\n",rare,each);return 1;}
    printf("clock reads of the worker for 201 commands: %u, with the marker %u; ",rare,each);
    CloseHandle(inside_driver);CloseHandle(leave_driver);DeleteCriticalSection(&h5q_lock);
    puts("PASS real worker/queue begin/end/wait/stop: synchronous reply, ring-pressure publication and cleanup/shutdown posted inside bounded-driver-wait emulation all progress without starvation");
}
'''
        hd = headers()
        hd['event_wait.h'] = (ROOT / 'android/render/h5r_gles_event_wait.h').read_text(encoding='utf8')
        hd['core.h'] = '\n'.join(function(queue, sig) for sig in (
            'static void h5q_wake(', 'static void h5q_publish(', 'static void h5q_publish_commands(',
            'static void h5q_wait_for(',
            'static void h5q_wait(', 'static void *h5q_begin(', 'static void h5q_end('))
        hd['worker.h'] = function(queue, 'static void *h5q_worker(')
        hd['stop.h'] = function(queue, 'static void h5q_stop(')
        compile_probe('gles_block_real_worker', b + code, hd, compiler_override=COMPILER,
                      extra_flags=('/clang:-Wno-unused-parameter', '/clang:-Wno-unused-function', '/clang:-Wno-unused-variable'))

    def test_idle_only_fairness_cancellation_capacity_and_snapshot(self):
        gl = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        b = base().replace('static unsigned next_name, generated, deleted, fences, deleted_sync;',
                           'static unsigned next_name, generated, deleted, fences, deleted_sync, blocks, signals;')
        b = b.replace('static void h5q_event_signal(void) {}', 'static void h5q_event_signal(void) {++signals;}')
        b = b.replace('if(wait_failed)return GL_WAIT_FAILED;',
                      'if(ns){assert(ns==500000);++blocks;}if(wait_failed)return GL_WAIT_FAILED;')
        b = b.replace('return timeout && !ns ?', 'return timeout ?')
        code = r'''
typedef struct {int id;} backend;
static const backend h5r_gles_backend={1},other={2};
typedef struct {const backend *be;} device;
typedef struct {unsigned type;device *dev;void *backend;} h5r_query;
typedef struct {h5q_event *event;} gl_query;
typedef struct {void *event;uint64_t generation;} h5r_query_wait;
static unsigned waited;
static uint64_t waited_generation;
static void h5q_event_wait_status(_Atomic uint64_t *c,_Atomic uint64_t *f,_Atomic uint64_t *a,_Atomic uint64_t *r,uint64_t g) {
    (void)c;(void)f;(void)a;(void)r;++waited;waited_generation=g;
}
#include "prepare.h"
#include "wait.h"
int main(void) {
    h5q_event_block_enabled=1;timeout=1;
    h5q_event *e=h5q_event_new();unsigned before=head;
    h5q_event_issue(e);assert(head==before+1 && e->issued==1);drain();assert(fences==1);
    assert(!e->watch_active); /* Issue still fences immediately; demand arms observation. */
    device d={&h5r_gles_backend};gl_query q={e};h5r_query h={8,&d,&q};h5r_query_wait w;
    assert(h5r_gles_query_wait_prepare(&h,&w) && w.event==e);h5r_gles_query_wait(&w);
    assert(!h5q_event_ready(e));drain();assert(e->watch_active);
    assert(h5r_gles_query_wait_prepare(&h,&w) && w.event==e && w.generation==1);
    unsigned refs=atomic_load(&e->refs);assert(refs==3);
    h5q_event_issue(e);drain(); /* snapshot must keep generation 1, never reread issued=2 */
    h5r_gles_query_wait(&w);assert(waited==2 && waited_generation==1 && !w.event);
    assert(signals && atomic_load(&e->refs)==2 && e->issued==2);
    assert(!h5q_event_ready(e));drain();assert(e->watch_active);
    before=signals;worker=1;h5q_device_reset_worker(NULL);worker=0;
    assert(signals>before && h5q_event_ready(e)==-1 && !e->sync);
    h5q_event_destroy(e);drain();
    e=h5q_event_new();h5q_event_issue(e);drain();assert(!h5q_event_ready(e));drain();
    wait_failed=no_context=1;before=signals;worker=1;
    assert(h5q_event_idle_worker(0));worker=0;
    assert(atomic_load(&e->failed)==1 && !atomic_load(&e->completed) && signals>before);
    wait_failed=no_context=0;h5q_event_destroy(e);drain();
    h5q_event *es[3];
    for(unsigned i=0;i<3;++i) {
        es[i]=h5q_event_new();h5q_event_issue(es[i]);drain();assert(!h5q_event_ready(es[i]));drain();
    }
    worker=1;atomic_store(&h5q_head,17);before=blocks;
    assert(!h5q_event_idle_worker(16) && blocks==before);
    atomic_store(&h5q_head,16);atomic_store(&h5q_quit,1);assert(!h5q_event_idle_worker(16));
    atomic_store(&h5q_quit,0);h5q_event_block_enabled=0;assert(!h5q_event_idle_worker(16));
    h5q_event_block_enabled=1;
    h5q_geometry_slots[0].fence=glFenceSync(7,0);h5q_geometry_pending=1;
    for(unsigned i=0;i<3;++i) {assert(h5q_event_watch_head==es[i]);assert(h5q_event_idle_worker(16));}
    assert(blocks==before+3 && h5q_geometry_pending==1);
    timeout=0;for(unsigned i=0;i<3;++i)assert(h5q_event_idle_worker(16));
    assert(!h5q_event_watch_active && !h5q_geometry_pending);worker=0;
    for(unsigned i=0;i<3;++i)h5q_event_destroy(es[i]);drain();
    /* A detached snapshot survives destruction of its query's owning reference. */
    timeout=1;e=h5q_event_new();h5q_event_issue(e);drain();assert(!h5q_event_ready(e));drain();
    q.event=e;assert(h5r_gles_query_wait_prepare(&h,&w) && w.event==e);
    h5q_event_destroy(e);drain();assert(atomic_load(&e->refs)==1);
    h5r_gles_query_wait(&w);assert(!w.event); /* consumes the last reference */
    h5q_event *many[130];
    for(unsigned i=0;i<130;++i) {many[i]=h5q_event_new();h5q_event_issue(many[i]);}
    drain();assert(h5q_event_watch_count==128);
    q.event=many[129];assert(!h5r_gles_query_wait_prepare(&h,&w) && !w.event);
    assert(!h5q_event_ready(many[129]));drain();assert(!many[129]->watch_active);
    timeout=0;assert(!h5q_event_ready(many[129]));drain();assert(h5q_event_ready(many[129]));
    timeout=1;for(unsigned i=0;i<130;++i)h5q_event_destroy(many[i]);drain();
    e=h5q_event_new();q.event=e;h5q_event_issue(e);drain();assert(!h5q_event_ready(e));drain();
    assert(h5r_gles_query_wait_prepare(&h,&w));before=signals;
    h5q_async_cleanup();drain();assert(signals>before && atomic_load(&e->failed)==1 && !e->sync);
    h5r_gles_query_wait(&w);h5q_event_destroy(e);drain();
    /* Never cast a foreign backend pointer, even with live GLES global state. */
    h.backend=(void *)1;d.be=&other;assert(!h5r_gles_query_wait_prepare(&h,&w));
    d.be=&h5r_gles_backend;h5q_active=0;assert(!h5r_gles_query_wait_prepare(&h,&w));
    h5q_active=1;h5q_event_block_enabled=0;assert(!h5r_gles_query_wait_prepare(&h,&w));
    assert(deleted_sync==fences && !h5q_event_watch_count && !replies);
    puts("PASS immediate END, empty-queue/quit/mode gates, event/geometry fairness, reissue/reset/destroy/shutdown cancellation, capacity fallback, retained snapshots and backend gate");
}
'''
        hd = headers()
        hd['prepare.h'] = function(gl, 'int h5r_gles_query_wait_prepare(')
        hd['wait.h'] = function(gl, 'void h5r_gles_query_wait(')
        compile_probe('gles_block_protocol', b + code, hd, compiler_override=COMPILER,
                      extra_flags=('/clang:-Wno-unused-parameter', '/clang:-Wno-unused-function'))

    def test_marker_combinations(self):
        s = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        setup = s[s.index('    h5q_event_watch_enabled ='):s.index('    h5q_event_verbose =')]
        code = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned markers;
static int h5q_event_watch_enabled,h5q_event_watch_legacy,h5q_event_block_enabled;
static int gles_pool_marker(const char *n) {
    const char *names[]={"gles-no-event-watch","gles-old-event-watch","gles-no-event-block"};
    for(unsigned i=0;i<3;++i)if(!strcmp(n,names[i]))return (markers>>i)&1;
    assert(0);return 0;
}
static void init(void) {
''' + setup + r'''
}
int main(void) {
    for(markers=0;markers<8;++markers) {
        init();assert(h5q_event_watch_enabled==!(markers&1));
        assert(h5q_event_watch_legacy==!!(markers&2));
        assert(h5q_event_block_enabled==(!(markers&1)&&!(markers&2)&&!(markers&4)));
    }
    puts("PASS all eight event marker combinations");
}
'''
        compile_probe('gles_block_markers', code, {})

    def test_guest_getdata_pins_release_reissue_and_flags(self):
        gl = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        objects = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
        com = (ROOT / 'android/host/com.c').read_text(encoding='utf8')
        b = base()
        code = r'''
#include <time.h>
#include <errno.h>
typedef struct void_com_object {void *cls;uint32_t guest;int refs;void (*destroy)(struct void_com_object *);} void_com_object;
typedef struct h5r_device h5r_device;
typedef struct h5r_query h5r_query;
typedef struct {
    void (*query_issue)(h5r_device *,h5r_query *,uint32_t);
    int (*query_result)(h5r_device *,h5r_query *,uint32_t *);
    void (*query_destroy)(h5r_device *,h5r_query *);
} backend;
struct h5r_device {void_com_object com;const backend *be;uint64_t query_wait_ns;unsigned query_event_polls,query_occlusion_polls,query_event_flushes,query_poll_flushes;struct {uint32_t viewport[4];} st;};
struct h5r_query {void_com_object com;h5r_device *dev;uint32_t type;int issued,ended;uint32_t polls;void *backend;};
typedef struct {void *event;uint64_t generation;} h5r_query_wait;
static const backend h5r_gles_backend;
static h5r_device *h5r_dev;
static h5r_query *current;
static struct {int occlusion_needs_flush;} G;
static uint32_t mem[32],args[4];
#define MEM32(a) mem[(a)/4]
#define FOURCC(a,b,c,d) ((uint32_t)(a)|(uint32_t)(b)<<8|(uint32_t)(c)<<16|(uint32_t)(d)<<24)
#define D3D_OK 0
#define S_FALSE_D3D 1
#define GL_QUERY_RESULT_AVAILABLE 1
#define GL_QUERY_RESULT 2
#define GL_ANY_SAMPLES_PASSED_CONSERVATIVE 3
#define AUDIT_GL(op,name,amount,call) (call)
#define AUDIT_GL_RESULT(type,op,name,amount,call) (call)
#define COM_METHOD(p,n,a) static uint32_t p##_##n(void)
#define QRY current
#define ARG(i) args[i]
static int owned=1,action,released_query,released_device,freed_query,freed_device,waits,sleeps,prepare_yield;
static uint64_t expected_generation;
static void *objects[16];static int com_lock;
static int pthread_mutex_lock(int *p) {(void)p;return 0;}
static int pthread_mutex_unlock(int *p) {(void)p;return 0;}
static void void_gfree(uint32_t p) {(void)p;}
static void com_direct_set(uint32_t guest,const void *object) {(void)guest;(void)object;}
#include "com.h"
static void own_thread(void) {assert(owned);}
static void h5r_renderer_failed(int lost,const char *r) {(void)lost;(void)r;assert(0);}
static void glBeginQuery(GLenum t,GLuint n) {(void)t;(void)n;}
static void glEndQuery(GLenum t) {(void)t;}
static void glGetQueryObjectuiv(GLuint n,GLenum what,GLuint *v) {(void)n;(void)what;*v=0;}
#include "query_type.h"
static void guest_action(void);
static uint64_t void_perf_now_ns(void) {static uint64_t t;return ++t;}
static void void_blocking_begin(void) {assert(owned);owned=0;if(action==2)guest_action();}
static void void_blocking_end(void) {assert(!owned);owned=1;}
static int nanosleep(const struct timespec *d,struct timespec *r) {(void)r;assert(!owned&&d->tv_nsec==50000);++sleeps;if(action==1)guest_action();return 0;}
static void h5q_event_wait_status(_Atomic uint64_t *c,_Atomic uint64_t *f,_Atomic uint64_t *a,_Atomic uint64_t *r,uint64_t g) {
    (void)c;(void)f;(void)a;(void)r;assert(!owned && g==expected_generation);++waits;
    assert(!freed_query && !freed_device);if(action==1)guest_action();
}
#include "gl_helpers.h"
static int backend_result(h5r_device *d,h5r_query *q,uint32_t *v) {
    if(prepare_yield) {prepare_yield=0;owned=0;guest_action();owned=1;}
    return gl_query_result(d,q,v);
}
static const backend h5r_gles_backend={gl_query_issue,backend_result,gl_query_destroy};
#include "pending.h"
#include "data.h"
#include "get.h"
#include "issue.h"
#include "destroy.h"
static void destroy_query(void_com_object *o) {assert(owned && h5r_dev && h5r_dev->com.refs);++freed_query;query_destroy(o);}
static void destroy_device(void_com_object *o) {assert(owned);++freed_device;free(o);h5r_dev=NULL;}
static void guest_action(void) {
    assert(!owned);owned=1;
    if(action==1) {
        assert(void_com_release(&current->com)==1);released_query=1;
        assert(void_com_release(&h5r_dev->com)==1);released_device=1;
        action=0;
    } else if(action==2) {
        args[1]=1;assert(qry_Issue()==0);drain();assert(current->polls==0);
    }
    owned=0;
}
static void setup(void) {
    action=released_query=released_device=freed_query=freed_device=waits=sleeps=prepare_yield=0;
    h5q_active=1;h5q_event_block_enabled=1;timeout=1;
    h5r_dev=calloc(1,sizeof *h5r_dev);current=calloc(1,sizeof *current);assert(h5r_dev&&current);
    h5r_dev->com=(void_com_object){NULL,16,1,destroy_device};h5r_dev->be=&h5r_gles_backend;
    current->com=(void_com_object){NULL,8,1,destroy_query};current->dev=h5r_dev;current->type=8;
    objects[1]=current;objects[2]=h5r_dev;MEM32(12)=1;MEM32(20)=2;
    current->backend=gl_query_create(h5r_dev,8);args[1]=1;assert(qry_Issue()==0);drain();
    h5q_event *e=((gl_query *)current->backend)->event;assert(!h5q_event_ready(e));drain();
    expected_generation=e->issued;current->polls=8;args[1]=0;args[2]=0;args[3]=1;
}
static void cleanup(void) {
    if(!released_query)void_com_release(&current->com);
    if(!released_device)void_com_release(&h5r_dev->com);
    drain();assert(freed_query==1 && freed_device==1 && !h5q_event_watch_count);
}
int main(void) {
    setup();action=1;assert(qry_GetData()==1);assert(waits==1&&!sleeps&&freed_query==1&&freed_device==1);cleanup();
    setup();action=2;assert(qry_GetData()==1);assert(waits==1&&current->polls==0);
    assert(((gl_query *)current->backend)->event->issued==2 && current->com.refs==1);action=0;cleanup();
    setup();action=1;prepare_yield=1;assert(qry_GetData()==1);assert(freed_query==1&&freed_device==1);cleanup();
    setup();args[3]=0;assert(qry_GetData()==1);assert(!waits&&!sleeps&&current->polls==8);cleanup();
    setup();current->polls=0;for(unsigned i=0;i<8;++i)assert(qry_GetData()==1);assert(!waits&&!sleeps);cleanup();
    setup();h5q_event_block_enabled=0;action=1;assert(qry_GetData()==1);assert(!waits&&sleeps==1&&freed_query==1);cleanup();
    setup();h5q_event *e=((gl_query *)current->backend)->event;
    worker=1;h5q_event_unwatch(e);worker=0;
    assert(qry_GetData()==1 && waits==1 && !sleeps);cleanup();
    setup();e=((gl_query *)current->backend)->event;worker=1;h5q_event_unwatch(e);worker=0;
    atomic_store(&e->watch_refused_generation,e->issued);action=1;
    assert(qry_GetData()==1 && !waits && sleeps==1 && freed_query==1);cleanup();
    assert(deleted_sync==fences);
    puts("PASS actual GetData/Issue/COM refcount helpers: release during condition/fallback/queue-pressure yield, captured generation across reissue, pins before every yield, FLUSH-only, eight immediate polls, balanced destruction");
}
'''
        hd = headers()
        hd['com.h'] = function(com, 'uint32_t void_com_addref(') + '\n' + function(com, 'uint32_t void_com_release(')
        hd['query_type.h'] = gl[gl.index('typedef struct gl_query {'):gl.index('} gl_query;') + len('} gl_query;')]
        hd['gl_helpers.h'] = '\n'.join(function(gl, sig) for sig in (
            'static void *gl_query_create(', 'static void gl_query_issue(', 'static int gl_query_result(',
            'static void gl_query_destroy(', 'int h5r_gles_query_wait_prepare(', 'void h5r_gles_query_wait('))
        hd['pending.h'] = function(objects, 'static uint32_t pending(')
        hd['data.h'] = function(objects, 'static uint32_t query_data(')
        hd['get.h'] = function(objects, 'COM_METHOD(qry, GetData,')
        hd['issue.h'] = function(objects, 'COM_METHOD(qry, Issue,')
        hd['destroy.h'] = function(objects, 'static void query_destroy(')
        compile_probe('gles_block_guest_lifetime', b + code, hd, compiler_override=COMPILER,
                      extra_flags=('/clang:-Wno-unused-parameter', '/clang:-Wno-unused-function'))


    def test_production_wait_with_real_threads(self):
        wait = 'static int h5q_batch;\n' + (ROOT / 'android/render/h5r_gles_event_wait.h').read_text(encoding='utf8')
        # Windows host adapter supplies real mutex/condition/thread operations.
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <errno.h>
#include <windows.h>
#include <process.h>
#define memory_order_acquire __ATOMIC_ACQUIRE
#define memory_order_release __ATOMIC_RELEASE
#define atomic_load_explicit __c11_atomic_load
#define atomic_store_explicit __c11_atomic_store
#define CLOCK_REALTIME 0
static CRITICAL_SECTION h5q_lock;
static CONDITION_VARIABLE h5q_to_game;
static int h5q_game_clock;
static int clock_gettime(int clock,struct timespec *t) {(void)clock;timespec_get(t,TIME_UTC);return 0;}
static int pthread_mutex_lock(CRITICAL_SECTION *m) {EnterCriticalSection(m);return 0;}
static int pthread_mutex_unlock(CRITICAL_SECTION *m) {LeaveCriticalSection(m);return 0;}
static int pthread_cond_broadcast(CONDITION_VARIABLE *c) {WakeAllConditionVariable(c);return 0;}
static _Atomic unsigned waits,timeouts;
static int pthread_cond_timedwait(CONDITION_VARIABLE *c,CRITICAL_SECTION *m,const struct timespec *d) {
    struct timespec now;timespec_get(&now,TIME_UTC);
    int64_t ns=(d->tv_sec-now.tv_sec)*INT64_C(1000000000)+d->tv_nsec-now.tv_nsec;
    __c11_atomic_fetch_add(&waits,1,__ATOMIC_RELAXED);
    int r=ns<=0?ETIMEDOUT:(SleepConditionVariableCS(c,m,(DWORD)((ns+999999)/1000000))?0:ETIMEDOUT);
    if(r)__c11_atomic_fetch_add(&timeouts,1,__ATOMIC_RELAXED);
    return r;
}
#include "wait.h"
static _Atomic uint64_t completed,failed,armed,refused,requested;
static _Atomic unsigned stop;
static unsigned __stdcall publisher(void *unused) {
    (void)unused;
    while(!__c11_atomic_load(&stop,__ATOMIC_ACQUIRE)) {
        uint64_t n=atomic_load_explicit(&requested,memory_order_acquire);
        if(n>atomic_load_explicit(&completed,memory_order_acquire)) {
            if(n&1)SwitchToThread();
            atomic_store_explicit(&armed,n,memory_order_release); /* no arming signal */
            atomic_store_explicit(&completed,n,memory_order_release);
            h5q_event_signal();
        } else SwitchToThread();
    }
    return 0;
}
int main(void) {
    InitializeCriticalSection(&h5q_lock);InitializeConditionVariable(&h5q_to_game);
    HANDLE t=(HANDLE)_beginthreadex(NULL,0,publisher,NULL,0,NULL);assert(t);
    unsigned rounds=0;ULONGLONG until=GetTickCount64()+2200;
    while(GetTickCount64()<until) {
        uint64_t n=++rounds;
        atomic_store_explicit(&armed,(n&1)?0:n,memory_order_release);
        if(!(n%3)) {
            /* Signal before registration: the generation recheck must skip wait. */
            atomic_store_explicit(&completed,n,memory_order_release);h5q_event_signal();
            unsigned before=__c11_atomic_load(&waits,__ATOMIC_RELAXED);
            h5q_event_wait_status(&completed,&failed,&armed,&refused,n);
            assert(__c11_atomic_load(&waits,__ATOMIC_RELAXED)==before);
        } else {
            atomic_store_explicit(&requested,n,memory_order_release);
            h5q_event_wait_status(&completed,&failed,&armed,&refused,n);
            while(atomic_load_explicit(&completed,memory_order_acquire)<n) SwitchToThread();
        }
    }
    __c11_atomic_store(&stop,1,__ATOMIC_RELEASE);assert(WaitForSingleObject(t,1000)==WAIT_OBJECT_0);CloseHandle(t);
    assert(rounds>30);
    assert(__c11_atomic_load(&waits,__ATOMIC_RELAXED)>0);
    assert(__c11_atomic_load(&timeouts,__ATOMIC_RELAXED)*2<__c11_atomic_load(&waits,__ATOMIC_RELAXED));
    /* An unarmed generation still sleeps; failure/refusal returns immediately. */
    unsigned before=__c11_atomic_load(&waits,__ATOMIC_RELAXED);
    atomic_store_explicit(&armed,0,memory_order_release);
    h5q_event_wait_status(&completed,&failed,&armed,&refused,rounds+1);
    assert(__c11_atomic_load(&waits,__ATOMIC_RELAXED)>before);
    before=__c11_atomic_load(&waits,__ATOMIC_RELAXED);
    atomic_store_explicit(&armed,rounds+1,memory_order_release);
    atomic_store_explicit(&failed,rounds+1,memory_order_release);
    h5q_event_wait_status(&completed,&failed,&armed,&refused,rounds+1);
    atomic_store_explicit(&refused,rounds+2,memory_order_release);
    h5q_event_wait_status(&completed,&failed,&armed,&refused,rounds+2);
    assert(__c11_atomic_load(&waits,__ATOMIC_RELAXED)==before);
    /* No publisher: bound is one millisecond (allow host scheduler overshoot). */
    atomic_store_explicit(&armed,rounds+3,memory_order_release);
    ULONGLONG start=GetTickCount64();h5q_event_wait_status(&completed,&failed,&armed,&refused,rounds+3);
    assert(GetTickCount64()-start<100 && !h5q_event_waiting);
    DeleteCriticalSection(&h5q_lock);
    printf("PASS real-thread lost-wake stress: %u generations, %u condition waits, bounded timeout, completion-before-register, unarmed/failure\n",rounds,__c11_atomic_load(&waits,__ATOMIC_RELAXED));
}
'''
        compile_probe('gles_event_real_threads', code, {'wait.h': wait}, compiler_override=COMPILER,
                      extra_flags=('/clang:-Wno-unused-function',))

    def test_geometry_fence_after_present_depth_discard(self):
        gl = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        present = function(gl, 'static void gl_present(')
        block = present[present.index('    if (G.early_depth_discard'):present.index('    route_present(')]
        b = base()
        b = b.replace('static unsigned next_name, generated, deleted, fences, deleted_sync;',
                            'static unsigned next_name, generated, deleted, fences, deleted_sync;\nstatic char trace[128];static unsigned trace_n;')
        b = b.replace('return (void *)(uintptr_t)++fences;', "trace[trace_n++]='F';return (void *)(uintptr_t)++fences;")
        b = b.replace('static void glFlush(void) { assert(worker || !h5q_active); }',
                            "static void glFlush(void) { assert(worker || !h5q_active);trace[trace_n++]='L'; }")
        # An inline context makes GL ordering directly observable, without a model.
        code = r'''
typedef int GLint;
typedef struct {unsigned name,rb,samples,width,height;} gl_tex;
typedef struct {void *backend;} h5r_image;
typedef struct {h5r_image img;int has_gpu;} surface;
typedef struct {surface *auto_depth,*backbuffer;} h5r_device;
static struct {
    int early_depth_discard,fbo_count;unsigned cur_fbo;
    struct {unsigned fbo,color,depth_rb,face,level;} fbos[1];
    struct {unsigned early_discards,skipped_reopens,blits;} pass;
} G;
static int void_verbose;
#define GL_TEXTURE_2D 10
#define GL_READ_FRAMEBUFFER 11
#define GL_DRAW_FRAMEBUFFER 12
#define GL_SCISSOR_TEST 13
#define GL_TRUE 1
#define GL_COLOR_BUFFER_BIT 16
#define GL_NEAREST 17
#define GL_LINEAR 18
#define AUDIT_GL(kind,name,arg,call) (call)
static void gl_pass_discard(unsigned planes) {assert(planes==6);trace[trace_n++]='D';}
static unsigned fbo_for(unsigned n,unsigned t,unsigned a,unsigned b,unsigned z,unsigned samples) {
    (void)n;(void)t;(void)a;(void)b;(void)z;(void)samples;return 7;
}
static void gles_geometry_frame(uint32_t w) {
    (void)w;h5q_geometry_end args={0};args.slot=&h5q_geometry_slots[0];args.serial=1;
    h5q_geometry_run_end(&args);
}
static void glBindFramebuffer(unsigned t,unsigned f) {(void)t;(void)f;}
static void glDisable(unsigned v) {(void)v;}
static void glColorMask(int a,int b,int c,int d) {(void)a;(void)b;(void)c;(void)d;}
static void glClearColor(int a,int b,int c,int d) {(void)a;(void)b;(void)c;(void)d;}
static void glClear(unsigned v) {(void)v;}
static int gamma_present(h5r_device *d,gl_tex *b,int x,int y,int w,int h) {(void)d;(void)b;(void)x;(void)y;(void)w;(void)h;return 0;}
static void h5r_fit(unsigned w,unsigned h,unsigned sw,unsigned sh,int *x,int *y,int *ow,int *oh) {
    (void)sw;(void)sh;*x=*y=0;*ow=w;*oh=h;
}
static void glBlitFramebuffer(int a,int b,int c,int d,int e,int f,int g,int h,unsigned bits,unsigned filter) {
    (void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)g;(void)h;(void)bits;(void)filter;trace[trace_n++]='B';
}
#include "final.h"
static void present_part(h5r_device *d,h5r_image *shown,gl_tex *bb) {
    unsigned geometry_workload=100;int sw=100,sh=100;
#include "present.h"
}
int main(void) {
    h5q_active=0;timeout=1;
    gl_tex color={11,0,4,100,100},depth={0,12,4,100,100};
    surface back={{&color},1},z={{&depth},1};h5r_device d={&z,&back};
    G.fbo_count=1;G.cur_fbo=99;
    G.fbos[0].fbo=99;G.fbos[0].color=11;G.fbos[0].depth_rb=12;
    for(unsigned early=0;early<2;++early) {
        G.early_depth_discard=early;trace_n=0;
        present_part(&d,&back.img,&color);assert(trace_n==4 && !memcmp(trace,"DFLB",4));
        h5q_run_async_cleanup(NULL);
    }
    trace_n=0;G.cur_fbo=98;G.early_depth_discard=1;
    present_part(&d,&back.img,&color);assert(trace_n==3 && !memcmp(trace,"FLB",3));
    h5q_run_async_cleanup(NULL);assert(fences==deleted_sync);
    puts("PASS actual present slice and geometry callback: discard -> sampling fence -> flush -> blit, both attachment policies, stale-FBO guard, colour preserved");
}
'''
        hd = headers()
        hd['present.h'] = block
        hd['final.h'] = function((ROOT / 'android/render/h5r_gl_pass.h').read_text(encoding='utf8'),
                                 'static inline int h5r_gl_final_depth(')
        compile_probe('gles_event_present_order', b + code, hd, compiler_override=COMPILER,
                      extra_flags=('/clang:-Wno-unused-parameter', '/clang:-Wno-unused-function'))


if __name__ == '__main__':
    unittest.main()
