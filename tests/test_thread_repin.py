"""Run the production affinity selection and guest machine entry/reentry bodies."""
import unittest
from test_static_tls import ROOT, compile_probe
from test_user32_startup import body


HARNESS = r'''
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define PORT_CORES_IMPLEMENTATION
#include "core_fight.h"
#include "core_fight.c"
#define CPU_SETSIZE 8
#define CPU_EQUAL(a,b) (*(a)==*(b))
typedef uint64_t cpu_set_t;
#define CPU_ZERO(p) (*(p)=0)
#define CPU_SET(i,p) (*(p)|=UINT64_C(1)<<(i))
#define CPU_ISSET(i,p) (!!(*(p)&(UINT64_C(1)<<(i))))
static cpu_set_t big_cores, applied_mask;
static int big_cores_count, big_cores_once;
static long capacities[8], frequencies[8];
static const char *environment;
static unsigned set_calls, get_calls, saved, loaded;
static uint64_t coarse_ns;
static const char *core_option, *core_source, *fight_option, *force_option;
static cpu_set_t t_pin_observed, native_worker_original_mask;
static int core_pinning_enabled, core_fight_mode_value, core_fight_lock;
static int t_pin_observed_valid, native_worker_original_valid, core_fight_line_ready;
static char core_fight_line[160];
static core_fight game_thread_fights;
#define _SC_NPROCESSORS_CONF 1
static long sysconf(int key) {assert(key==_SC_NPROCESSORS_CONF);return CPU_SETSIZE;}
static int t_machine_owned;
static unsigned core_epoch=1, t_core_epoch, t_core_acquires;
static uint64_t core_probe_at, core_pool_moved, core_summary_at, core_summary_since, t_pin_lifecycle;
static int core_abandoned, core_android_valid, core_cpu_count, core_monitor_started;
static cpu_set_t core_android_mask;
static core_cpu core_hardware[CPU_SETSIZE];
static unsigned core_putbacks, core_pin_failures, cpu_queries, monitor_creates, fallback_sets;
static unsigned fight_lines, pool_lines, summary_lines, failure_lines;
static char last_log[512];
static int t_pin_attempted, t_pin_failed, simulated_cpu=7;
static cpu_set_t clip_mask=255;
static cpu_set_t reject_mask;
static long allowed[8], online[8];
typedef int pthread_t;
static int monitor_error;
static int pthread_create(pthread_t *t,void *a,void *(*f)(void *),void *v) {
    (void)t;(void)a;(void)f;(void)v;++monitor_creates;return monitor_error;
}
static int pthread_detach(pthread_t t) {(void)t;return 0;}
static void core_learn_locked(uint64_t now);
static void core_summary_locked(uint64_t now);
static unsigned long long core_mask_bits(const cpu_set_t *mask);

static int lock_depth, affinity_error, affinity_query_error, mlock, mcond;
static int *locked_mutex;
static uint64_t ticket_next,ticket_serving,t_lock_wait_ns;
typedef struct {int regs,depth;} void_thread;
static void_thread guest;
static void_thread *t_self=&guest;
static void_thread *void_thread_self(void) {return t_self;}
static void void_regs_save(int *p) {(void)p;++saved;}
static void void_regs_load(int *p) {(void)p;++loaded;}
static void void_fatal(const char *p) {(void)p;abort();}
static uint64_t now_ns(void) {return coarse_ns;}
static void pthread_mutex_lock(int *p) {assert(!lock_depth++);locked_mutex=p;}
static void pthread_mutex_unlock(int *p) {assert(locked_mutex==p && !--lock_depth);locked_mutex=NULL;}
static void pthread_cond_wait(int *c,int *m) {(void)c;(void)m;abort();}
static void pthread_cond_broadcast(int *c) {(void)c;}
static void pthread_once(int *once,void (*fn)(void)) {if(!*once){*once=1;fn();}}
static char *mock_getenv(const char *key) {
    if(!strcmp(key,"PORT_OPTION_CORE_FIGHT"))return (char *)core_option;
    if(!strcmp(key,"PORT_OPTION_SOURCE_CORE_FIGHT"))return (char *)core_source;
    if(!strcmp(key,"VOID_GUEST_CORE_FIGHT"))return (char *)fight_option;
    if(!strcmp(key,"VOID_GUEST_CORE_POOL"))return (char *)force_option;
    assert(!strcmp(key,"VOID_BIG_CORES"));return (char *)environment;
}
#define getenv mock_getenv
static long cpu_value(int cpu,const char *name) {
    assert(cpu>=0 && cpu<8);
    assert(!lock_depth); /* No sysfs I/O under the policy lock. */
    if(!strcmp(name,"online"))return online[cpu];
    if(!strcmp(name,"cpufreq/scaling_max_freq"))return allowed[cpu];
    return !strcmp(name,"cpu_capacity") ? capacities[cpu] : frequencies[cpu];
}
static void void_log(const char *format,...) {
    va_list ap;va_start(ap,format);vsnprintf(last_log,sizeof last_log,format,ap);va_end(ap);
    if(strstr(last_log,"[cores] fight:"))++fight_lines;
    if(strstr(last_log,"[cores] pool:"))++pool_lines;
    if(strstr(last_log,"[cores] summary:"))++summary_lines;
    if(strstr(last_log,"[cores] pin failed:"))++failure_lines;
}
static int sched_setaffinity(int pid,size_t bytes,const cpu_set_t *mask) {
    assert(pid==0 && bytes==sizeof(cpu_set_t));
    assert(!lock_depth || (lock_depth==1 && locked_mutex==&core_fight_lock));
    ++set_calls;
    if(core_abandoned)++fallback_sets;
    if(affinity_error || *mask==reject_mask){errno=EPERM;return -1;}
    applied_mask=*mask & clip_mask;return 0;
}
static int sched_getaffinity(int pid,size_t bytes,cpu_set_t *mask) {
    assert(pid==0 && bytes==sizeof(cpu_set_t));++get_calls;
    if(affinity_query_error)return -1;
    *mask=applied_mask;return 0;
}
static int sched_getcpu(void) {++cpu_queries;return simulated_cpu;}
static void pin_guest_thread(void);
/* the lazy renewal's inputs: a coarse clock and the activity's lifecycle epoch (bit 0: paused) */
#include <time.h>
#define __thread
#define atomic_store(p,v) (*(p)=(v))
#define atomic_load(p) (*(p))
#define atomic_fetch_add_explicit(p,v,o) ((*(p))+=(v), (*(p))-(v))
#define atomic_compare_exchange_strong_explicit(p,e,v,o,f) ((*(p))==(*(e)) ? ((*(p))=(v),1) : ((*(e))=(*(p)),0))
#define memory_order_release 0
#define memory_order_acquire 0
#define atomic_load_explicit(p,o) (*(p))
#define memory_order_relaxed 0
#define CLOCK_MONOTONIC_COARSE 6
static volatile int pin_renewal_lazy;
static uint64_t lifecycle_state;
static int clock_gettime(int clock,struct timespec *ts) {
    assert(clock==CLOCK_MONOTONIC_COARSE);
    ts->tv_sec=(time_t)(coarse_ns/1000000000u);ts->tv_nsec=(long)(coarse_ns%1000000000u);return 0;
}
static int nanosleep(const struct timespec *a,struct timespec *b) {(void)a;(void)b;return 0;}
static uint64_t void_audio_pause_state(void) {return lifecycle_state;}
static int h5r_split_on;
static cpu_set_t h5r_split_game;
/* Tribes of the East: per-thread slots, holder bookkeeping and the checked pin (C1). */
static int t_slot=-1,registered,checked_calls,checked_rc=99,wait_dones,owner_begins,owner_ends;
static const char *big_cores_policy="big";
static void slot_register(void) {t_slot=0;++registered;}
static void pin_checked(int rc,int err) {(void)err;++checked_calls;checked_rc=rc;}
static void lock_wait_done(uint64_t waited) {(void)waited;++wait_dones;}
static void lock_owner_begin(void) {++owner_begins;}
static void lock_owner_end(void) {assert(lock_depth==1);++owner_ends;}
/* PRODUCTION */
static void reset(void) {
    memset(capacities,0,sizeof capacities);memset(frequencies,0,sizeof frequencies);
    big_cores=applied_mask=0;big_cores_count=big_cores_once=0;
    environment=core_option=core_source=fight_option=force_option=NULL;set_calls=get_calls=saved=loaded=0;affinity_error=affinity_query_error=lock_depth=0;
    t_pin_observed=0;core_pinning_enabled=core_fight_mode_value=t_pin_observed_valid=0;
    memset(&game_thread_fights,0,sizeof game_thread_fights);
    core_epoch=1;t_core_epoch=t_core_acquires=0;
    core_probe_at=core_pool_moved=core_summary_at=core_summary_since=t_pin_lifecycle=0;
    core_abandoned=core_android_valid=core_cpu_count=core_monitor_started=0;
    core_putbacks=core_pin_failures=cpu_queries=monitor_creates=fallback_sets=0;
    fight_lines=pool_lines=summary_lines=failure_lines=0;last_log[0]=0;
    t_pin_attempted=t_pin_failed=monitor_error=0;clip_mask=255;reject_mask=0;simulated_cpu=7;
    for(int i=0;i<8;++i){allowed[i]=-1;online[i]=1;}
    memset(core_hardware,0,sizeof core_hardware);
    t_slot=-1;registered=checked_calls=0;checked_rc=99;big_cores_policy="big";
    ticket_next=ticket_serving=t_lock_wait_ns=0;guest.depth=0;
}
static void pair(void) {void_machine_enter();void_machine_leave();}
int main(void) {
    reset();
    long tablet[]={221,221,221,221,996,996,996,1024};
    memcpy(capacities,tablet,sizeof tablet);
    pair();assert(set_calls==1 && applied_mask==0x80 && saved==1 && loaded==1);
    applied_mask=0xFF; /* Reproduce Android's external lifecycle reset. */
    void_machine_enter();assert(set_calls==2 && applied_mask==0x80 && void_machine_is_owned());
    void_machine_enter();assert(set_calls==2); /* Nested guest entry is not acquisition. */
    void_machine_leave();assert(set_calls==2 && guest.depth==1);
    void_blocking_begin();assert(!void_machine_is_owned());applied_mask=0xFF;
    void_blocking_end();assert(set_calls==3 && applied_mask==0x80 && guest.depth==1);
    void_machine_leave();assert(!guest.depth && !lock_depth && !void_machine_is_owned());
    applied_mask=0xFF;assert(set_calls==3); /* Host work alone does not repin. */
    affinity_error=1;pair();assert(set_calls==4 && applied_mask==0xFF && checked_rc==-1); /* Nonfatal OS denial, checked. */
    affinity_error=0;pair();assert(set_calls==5 && applied_mask==0x80 && checked_rc==0); /* Retry next acquisition. */
    assert(registered==1 && checked_calls==(int)set_calls && owner_begins==owner_ends);
    /* cores-near (VOID_BIG_CORES=near): the 996 cores within 5 % join CPU7; cores-none: no mask. */
    reset();memcpy(capacities,tablet,sizeof tablet);environment="near";pair();
    assert(set_calls==1 && applied_mask==0xF0 && !strcmp(big_cores_policy,"near"));
    reset();memcpy(capacities,tablet,sizeof tablet);environment="none";pair();assert(!set_calls && !strcmp(big_cores_policy,"none"));
    reset();memcpy(capacities,tablet,sizeof tablet);environment="big";pair();assert(set_calls==1 && applied_mask==0x80);
    reset();long g90t[]={435,435,435,435,435,435,1024,1024};
    memcpy(capacities,g90t,sizeof g90t);environment="near";pair();assert(set_calls==1 && applied_mask==0xC0);
    reset();memcpy(capacities,tablet,sizeof tablet);environment="0";pair();pair();assert(!set_calls);
    reset();for(int i=0;i<8;++i)capacities[i]=1024;pair();assert(!set_calls);
    reset();pair();assert(!set_calls); /* Unknown topology. */
    reset();capacities[0]=1024;pair();assert(!set_calls); /* One known CPU. */
    reset();long freq[]={1000,1000,1000,1000,3200000,3200000,3200000,3350000};
    memcpy(frequencies,freq,sizeof freq);pair();assert(set_calls==1 && applied_mask==0x80);
    /* lazy renewal (Tribes of the East): within a second and one lifecycle epoch, acquisitions keep the pin */
    reset();memcpy(capacities,tablet,sizeof tablet);void_pin_renewal_lazy(1);coarse_ns=5000000000ull;lifecycle_state=0;
    pair();assert(set_calls==1);pair();pair();assert(set_calls==1);
    coarse_ns+=999000000ull;pair();assert(set_calls==1);
    coarse_ns+=2000000ull;pair();assert(set_calls==2);           /* a second after the last pin */
    lifecycle_state=2;pair();assert(set_calls==3);                     /* Home and back: a new epoch */
    pair();assert(set_calls==3);
    void_pin_renewal_lazy(0);pair();pair();assert(set_calls==5);  /* off: every acquisition, as before */
    reset();long tied[]={221,221,1024,1024,0,0,0,0};
    memcpy(capacities,tied,sizeof tied);pair();assert(set_calls==1 && applied_mask==0x0C);
    /* Auto samples every guest, at most 100 getcpu calls/s process-wide. */
    reset();memcpy(capacities,tablet,sizeof tablet);
    for(int i=0;i<8;++i)frequencies[i]=i<4 ? 1000 : 3000;
    core_option="auto";coarse_ns=100000000000ull;void_pin_renewal_lazy(1);applied_mask=255;pair();
    assert(core_fight_mode_value==1 && core_cpu_count==8 && applied_mask==0x80 && !monitor_creates);
    for(unsigned i=0;i<100;++i) {coarse_ns+=1100000000ull;pair();}
    assert(!game_thread_fights.count && !game_thread_fights.sticky && applied_mask==0x80);
    unsigned queries=get_calls,pins=set_calls;
    for(unsigned i=0;i<1000;++i)pair();
    assert(get_calls-queries<=4 && set_calls==pins); /* Each 256th inspects, never blindly sets. */
    for(unsigned i=0;i<30;++i) {
        coarse_ns+=10000000ull;applied_mask=0x40;simulated_cpu=6;pair();
        assert(game_thread_fights.sticky==(i==29));
        assert(applied_mask==(i==29 ? 0xf0 : 0x80));
    }
    assert(!strcmp(big_cores_policy,"fast-pool") && monitor_creates==1 && fight_lines==1 && pool_lines==1);
    assert(cpu_queries<=132);void_pin_renewal_lazy(0);
    /* A three-tier CPU: renderer splitting CPU6/7 must not be learned as
     * vendor interference, even when the fast pool also contains CPU4/5. */
    reset();long split_caps[]={512,512,512,512,800,800,1024,1024};
    memcpy(capacities,split_caps,sizeof split_caps);
    for(int i=0;i<8;++i)frequencies[i]=i<4 ? 1000 : i<6 ? 2400 : 2800;
    core_option="auto";coarse_ns=300000000000ull;void_pin_renewal_lazy(1);pair();
    assert(big_cores==0xc0 && core_cpu_count==8);
    h5r_split_on=1;h5r_split_game=0x40;
    for(unsigned i=0;i<55;++i) {
        h5q_reassert_game(i&1);assert(applied_mask==0x40 && t_pin_observed==0x40);
        coarse_ns+=1100000000ull;pair();assert(applied_mask==0xc0);
    }
    assert(!game_thread_fights.count && !game_thread_fights.sticky && big_cores==0xc0);
    /* A failed split application cannot replace the expected mask. */
    affinity_error=1;h5q_reassert_game(1);assert(t_pin_observed==0xc0);
    affinity_error=0;
    for(unsigned i=0;i<30;++i) {
        h5q_reassert_game(1);applied_mask=0x10; /* Outside interference after the split. */
        coarse_ns+=10000000ull;simulated_cpu=4;pair();assert(game_thread_fights.sticky==(i==29));
    }
    assert(big_cores==0xf0);
    /* Successful restoration is intentional too. */
    applied_mask=0xc0;void_guest_affinity_changed();
    coarse_ns+=1100000000ull;unsigned corrections=game_thread_fights.next;pair();
    assert(game_thread_fights.next==corrections);void_pin_renewal_lazy(0);
    affinity_query_error=1;void_guest_affinity_changed();assert(!t_pin_observed_valid);
    affinity_query_error=0;pair();assert(t_pin_observed_valid);
    /* Failed prime corrections learn even when no successful mask exists. */
    reset();memcpy(capacities,tablet,sizeof tablet);
    for(int i=0;i<8;++i)frequencies[i]=i<4 ? 1000 : 3000;
    core_option="auto";applied_mask=255;affinity_error=1;coarse_ns=400000000000ull;
    void_pin_renewal_lazy(1);
    for(unsigned i=0;i<30;++i){coarse_ns+=10000000ull;pair();}
    assert(game_thread_fights.sticky && core_abandoned && monitor_creates==1);
    assert(!strcmp(big_cores_policy,"android-fallback") && fallback_sets==1);
    assert(failure_lines==1); /* Rejected corrections do not flood the log. */
    pins=set_calls;for(unsigned i=0;i<2000;++i){coarse_ns+=10000000ull;pair();}
    assert(set_calls==pins); /* Terminal fallback stops all periodic pin attempts. */
    t_core_epoch=0;pair();assert(set_calls==pins+1 && fallback_sets==2);pair();assert(set_calls==pins+1);
    coarse_ns+=60000000000ull;pair();assert(summary_lines==1 && strstr(last_log,"policy=android-fallback") && strstr(last_log,"put-backs/min="));
    /* A stably clipped pool is accepted; no put-backs from CPU6 vs requested CPU7. */
    reset();memcpy(capacities,tablet,sizeof tablet);
    for(int i=0;i<8;++i)frequencies[i]=i<4 ? 1000 : 3000;
    core_option="pool";clip_mask=0x40;applied_mask=255;coarse_ns=500000000000ull;pair();simulated_cpu=6;
    for(unsigned i=0;i<200;++i){coarse_ns+=10000000ull;pair();}
    assert(!core_abandoned && !core_putbacks && applied_mask==0x40 && monitor_creates==1);
    const char *live=NULL;assert(void_big_cores_mask(&live)==0xf0 && !strcmp(live,"fast-pool"));
    /* Clock changes wait five seconds; offline removal bypasses hysteresis;
       an empty selection retains the last published mask. Reads are outside lock. */
    clip_mask=255;simulated_cpu=7;
    unsigned published=core_epoch;
    allowed[7]=1000;coarse_ns=core_pool_moved+1000000000ull;core_refresh_once();
    assert(core_epoch==published && big_cores==0xf0);
    coarse_ns=core_pool_moved+5000000000ull;core_refresh_once();
    assert(core_epoch==published+1 && big_cores==0x70);
    coarse_ns+=100000000ull;online[6]=0;core_refresh_once();assert(big_cores==0x30);
    pins=set_calls;pair();assert(set_calls==pins+1 && applied_mask==0x30); /* epoch bypasses lazy gate */
    cpu_set_t retained=big_cores;for(int i=0;i<8;++i)online[i]=0;core_refresh_once();assert(big_cores==retained);
    /* Intentional lifecycle changes do not count as fights. */
    reset();memcpy(capacities,tablet,sizeof tablet);core_option="auto";
    for(int i=0;i<8;++i)frequencies[i]=i<4 ? 1000 : 3000;
    coarse_ns=600000000000ull;pair();
    for(unsigned i=0;i<40;++i){lifecycle_state+=2;applied_mask=255;coarse_ns+=10000000ull;pair();}
    assert(!game_thread_fights.count && !monitor_creates);
    /* QA precedence exercises the production initialization, not only the helper. */
    reset();memcpy(capacities,tablet,sizeof tablet);core_option="pool";force_option="1";fight_option="0";pair();
    assert(!core_fight_mode_value && !monitor_creates && !fight_lines && strstr(core_fight_line,"core_fight=off") && strstr(core_fight_line,"qa:VOID_GUEST_CORE_FIGHT"));
    assert(void_big_cores_mask(&live)==0x80 && !strcmp(live,"prime"));
    reset();memcpy(capacities,tablet,sizeof tablet);core_option="off";force_option="1";environment="none";pair();
    assert(!core_fight_mode_value && !set_calls && strstr(core_fight_line,"qa:VOID_BIG_CORES"));
    reset();memcpy(capacities,tablet,sizeof tablet);core_option="pool";force_option="0";pair();assert(core_fight_mode_value==1);
    /* Monitor creation failure is bounded, and the already selected pool works. */
    reset();memcpy(capacities,tablet,sizeof tablet);core_option="pool";monitor_error=EAGAIN;
    for(int i=0;i<8;++i)frequencies[i]=i<4 ? 1000 : 3000;
    pair();for(unsigned i=0;i<50;++i){coarse_ns+=10000000ull;pair();}
    assert(monitor_creates==1 && !core_abandoned && big_cores==0xf0);
    /* A forced-pool denial restores Android's original mask successfully once. */
    reset();memcpy(capacities,tablet,sizeof tablet);core_option="pool";reject_mask=0xf0;applied_mask=255;
    for(int i=0;i<8;++i)frequencies[i]=i<4 ? 1000 : 3000;
    pair();assert(core_abandoned && applied_mask==255 && fallback_sets==1);
    assert(void_big_cores_mask(&live)==255 && !strcmp(live,"android-fallback"));
    pins=set_calls;for(unsigned i=0;i<512;++i){coarse_ns+=10000000ull;pair();}assert(set_calls==pins);
    /* Failed Android-mask capture never applies an invented empty fallback. */
    reset();memcpy(capacities,tablet,sizeof tablet);core_option="pool";reject_mask=0xf0;affinity_query_error=1;applied_mask=255;
    for(int i=0;i<8;++i)frequencies[i]=i<4 ? 1000 : 3000;
    pair();assert(core_abandoned && !core_android_valid && !fallback_sets && applied_mask==255);
    /* Every guest is sampled, with one shared budget. 256th-acquisition reads
       catch an affinity reset even when sched_getcpu still reports prime. */
    reset();memcpy(capacities,tablet,sizeof tablet);core_option="auto";coarse_ns=800000000000ull;
    for(int i=0;i<8;++i)frequencies[i]=i<4 ? 1000 : 3000;
    pair();pair();unsigned sampled_before=cpu_queries;
    t_core_epoch=0;t_pin_attempted=t_pin_observed_valid=0;t_slot=1;pair();pair();assert(cpu_queries==sampled_before);
    applied_mask=0x40;simulated_cpu=7;t_core_acquires=255;pins=set_calls;pair();
    assert(game_thread_fights.count==1 && set_calls==pins+1 && applied_mask==0x80);
    reset();memcpy(capacities,tablet,sizeof tablet);core_option="off";core_source="saved";pair();
    assert(!core_fight_mode_value && strstr(core_fight_line,"core_fight=off (source: saved)"));
    reset();memcpy(capacities,tablet,sizeof tablet);core_option="auto";core_source="default:hyperos";pair();
    assert(core_fight_mode_value==1 && strstr(core_fight_line,"core_fight=auto (source: default:hyperos)"));
    puts("PASS guest acquire/reentry, lifecycle, owner/QA precedence, aggregate sampler, failed corrections, stable clipping, pool hysteresis/offline/empty, epochs, terminal Android fallback");
    return 0;
}
'''


class ThreadRepinTest(unittest.TestCase):
    def test_split_application_and_restoration_register_success(self):
        source=(ROOT/"android/render/h5r_gles.c").read_text(encoding="utf8")
        split=body(source,"static int gles_split_submit(")
        self.assertIn("if (sched_setaffinity(0, sizeof h5r_split_game, &h5r_split_game))",split)
        self.assertIn("void_guest_affinity_changed();\n    h5r_split_on = 1;",split)
        queue=(ROOT/"android/render/h5r_gles_submit.h").read_text(encoding="utf8")
        for signature in ("static int h5q_start(","static void h5q_stop("):
            self.assertRegex(body(queue,signature),
                             r"if \(!sched_setaffinity\(0, sizeof h5q_creator_mask, &h5q_creator_mask\)\)\s+"
                             r"void_guest_affinity_changed\(\);")

    def test_acquisition_reasserts_existing_guest_affinity(self):
        source=(ROOT/"android/host/threads.c").read_text(encoding="utf8")
        signatures=["long void_cpu_max_freq(","static void big_cores_init(void)\n{","static void core_pool_update_locked(",
                    "static void core_refresh_once(","static void *core_monitor(","static void core_learn_locked(uint64_t now)\n{",
                    "static void core_summary_locked(uint64_t now)\n{","static unsigned long long core_mask_bits(const cpu_set_t *mask)\n{",
                    "uint64_t void_big_cores_mask(",
                    "void void_pin_renewal_lazy(","static int pin_still_fresh(",
                    "void void_guest_affinity_changed(","static void pin_guest_thread(void)\n{",
                    "static void machine_acquire(","static void machine_release(",
                    "void void_machine_enter(","void void_machine_leave(",
                    "void void_blocking_begin(","void void_blocking_end(","int void_machine_is_owned("]
        # Include the opening brace to distinguish pinning's forward declaration.
        functions="\n".join(body(source,s) for s in signatures)
        queue=(ROOT/"android/render/h5r_gles_submit.h").read_text(encoding="utf8")
        functions += "\n" + body(queue,"static void h5q_reassert_game(")
        for edition in ("toe", "vanilla", "hof"):
            compile_probe("thread_repin_"+edition,HARNESS.replace("/* PRODUCTION */",functions),{},
                          extra_flags=() if edition=="toe" else ("/DHOMM5_LEGACY_UI",))


if __name__=="__main__":unittest.main()
