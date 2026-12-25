"""Exercise production pin/refresh bodies with scheduler, clock and firmware mocks."""
import unittest

from test_static_tls import ROOT, compile_probe
from test_thread_repin import HARNESS
from test_user32_startup import body


def production():
    source = (ROOT / 'android/host/threads.c').read_text(encoding='utf8')
    signatures = [
        'static void core_injection_read(', 'static void core_injection_update_locked(',
        'static int core_pool_pin(', 'static void core_retry_schedule_locked(',
        'static void core_restore_locked(', 'static void core_fallback_locked(',
        'static void core_retry_locked(', 'long void_cpu_max_freq(',
        'static void big_cores_init(void)\n{', 'static void core_pool_update_locked(',
        'static void core_refresh_once(', 'static void *core_monitor(',
        'static void core_learn_locked(uint64_t now)\n{',
        'static void core_summary_locked(uint64_t now)\n{',
        'static unsigned long long core_mask_bits(const cpu_set_t *mask)\n{',
        'uint64_t void_big_cores_mask(', 'void void_pin_renewal_lazy(',
        'static int pin_still_fresh(', 'void void_guest_affinity_changed(',
        'static void pin_guest_thread(void)\n{', 'static void machine_acquire(',
        'static void machine_release(', 'void void_machine_enter(', 'void void_machine_leave(',
        'void void_blocking_begin(', 'void void_blocking_end(', 'int void_machine_is_owned(',
    ]
    declarations = source[source.index('static _Atomic int core_retry_ready;'):
                          source.index('static void core_learn_locked(uint64_t now);')]
    declarations = declarations.replace('_Atomic ', '')
    queue = (ROOT / 'android/render/h5r_gles_submit.h').read_text(encoding='utf8')
    return declarations + '\n' + '\n'.join(body(source, s) for s in signatures) + '\n' + body(
        queue, 'static void h5q_reassert_game(')


MOCKS = r'''
#define PROP_VALUE_MAX 92
static int classification=-1;
static unsigned clock_calls, lock_calls, sysfs_calls, property_calls;
static const char *injected_property="";
static int void_perf_hyperos_classification(void) {return classification;}
static int __system_property_get(const char *key,char *value) {
    assert(!strcmp(key,"debug.homm5.core_pin_fail"));++property_calls;
    strcpy(value,injected_property);return (int)strlen(value);
}
#define atomic_store_explicit(p,v,o) (*(p)=(v))
'''


def harness():
    result = HARNESS.replace('/* PRODUCTION */', MOCKS + production())
    result = result.replace('return coarse_ns;', '++clock_calls;return coarse_ns;')
    result = result.replace('assert(!lock_depth++);', '++lock_calls;assert(!lock_depth++);')
    result = result.replace('assert(cpu>=0 && cpu<8);', '++sysfs_calls;assert(cpu>=0 && cpu<8);')
    # Mocks above must precede functions that count these operations.
    result = result.replace(MOCKS, '').replace('static cpu_set_t big_cores, applied_mask;',
                                               MOCKS + 'static cpu_set_t big_cores, applied_mask;')
    result = result.replace('assert(clock==CLOCK_MONOTONIC_COARSE);',
                            '++clock_calls;assert(clock==CLOCK_MONOTONIC_COARSE);')
    return result


SCENARIOS = r'''
static void setup(void) {
    reset();classification=0;injected_property="";
    core_retry_ready=core_recovering=core_retry_failures=core_inject_left=0;
    core_retry_at=core_retry_last=core_retry_lifecycle=core_recovered_at=0;
    core_inject_seen[0]=0;lifecycle_state=0;
    long tablet[]={221,221,221,221,996,996,996,1024};
    memcpy(capacities,tablet,sizeof tablet);
    for(int i=0;i<8;++i)frequencies[i]=i<4 ? 1000 : 3000;
    core_option="pool";applied_mask=255;coarse_ns=100000000000ull;
    void_pin_renewal_lazy(1);
}
static void fail(void) {reject_mask=0xf0;pair();assert(core_abandoned && applied_mask==255);}
static void fast(void) {
    unsigned sets=set_calls,gets=get_calls,clocks=clock_calls,locks=lock_calls,reads=sysfs_calls;
    for(unsigned i=0;i<10000;++i)pin_guest_thread();
    assert(set_calls==sets && get_calls==gets && clock_calls==clocks && lock_calls==locks && sysfs_calls==reads);
}
int main(void) {
    setup();fail();assert(core_retry_at==coarse_ns+5000000000ull && core_retry_failures==1);fast();
    unsigned epoch=core_epoch;
    coarse_ns=core_retry_at-1;core_refresh_once();assert(!core_retry_ready && core_epoch==epoch);
    unsigned reads=sysfs_calls;
    coarse_ns=core_retry_at;core_refresh_once();assert(core_retry_ready && core_epoch==epoch && sysfs_calls>reads);
    reject_mask=0;pin_guest_thread();assert(!core_abandoned && core_epoch==epoch+1 && applied_mask==0xf0);
    assert(core_retry_failures==1 && t_pin_observed==0xf0);
    /* A second guest participates once in the published epoch. */
    t_core_epoch=0;t_pin_attempted=t_pin_observed_valid=0;applied_mask=255;
    unsigned pins=set_calls;pin_guest_thread();assert(set_calls==pins+1 && applied_mask==0xf0);
    coarse_ns=core_recovered_at+120000000000ull;core_refresh_once();assert(!core_retry_failures);
    /* Repeated denials retain backoff even after brief successful recovery. */
    setup();fail();
    const unsigned delays[]={15,30,60,120,120,120};
    for(unsigned i=0;i<sizeof delays/sizeof delays[0];++i) {
        coarse_ns=core_retry_at;core_refresh_once();assert(core_retry_ready);
        pins=set_calls;pin_guest_thread();assert(core_abandoned && set_calls==pins+2);
        assert(core_retry_at==coarse_ns+(uint64_t)delays[i]*1000000000ull);fast();
    }
    reject_mask=0;coarse_ns=core_retry_at;core_refresh_once();pin_guest_thread();assert(!core_abandoned);
    reject_mask=0xf0;coarse_ns+=2000000000ull;pin_guest_thread();
    assert(core_abandoned && core_retry_at==coarse_ns+120000000000ull);
    /* Existing lifecycle signal accelerates one shared retry, with a five-second floor. */
    lifecycle_state=1;coarse_ns+=1000000000ull;core_refresh_once();assert(!core_retry_ready);
    lifecycle_state=2;core_refresh_once();assert(core_retry_at==core_retry_last+5000000000ull);
    coarse_ns=core_retry_at;core_refresh_once();assert(core_retry_ready);
    lifecycle_state=3;pin_guest_thread();assert(!core_retry_ready && core_abandoned);
    lifecycle_state=4;coarse_ns+=2000000000ull;core_refresh_once();
    coarse_ns=core_retry_at;core_refresh_once();reject_mask=0;pin_guest_thread();assert(!core_abandoned);
    /* Kernel clipping is valid only for a nonempty subset of fast CPUs. */
    setup();fail();reject_mask=0;coarse_ns=core_retry_at;core_refresh_once();clip_mask=0x40;
    pin_guest_thread();assert(!core_abandoned && t_pin_observed==0x40 && big_cores==0xf0);
    setup();fail();reject_mask=0;coarse_ns=core_retry_at;core_refresh_once();clip_mask=0x0f;
    pin_guest_thread();assert(core_abandoned && core_retry_failures==2);
    setup();fail();reject_mask=0;coarse_ns=core_retry_at;core_refresh_once();affinity_query_error=1;
    pin_guest_thread();assert(core_abandoned && core_retry_failures==2 && applied_mask==255);
    /* No fast/online/sysfs candidate cannot publish a trial or promote little CPUs. */
    setup();fail();for(int i=0;i<8;++i)online[i]=0;
    coarse_ns=core_retry_at;core_refresh_once();assert(!core_retry_ready && core_retry_failures==2);fast();
    /* A newly participating guest restores once even after a denied restore. */
    setup();fail();t_core_epoch=0;affinity_error=1;pins=set_calls;pin_guest_thread();
    assert(set_calls==pins+1 && t_core_epoch==core_epoch);fast();
    /* Compiled QA injection arms once per changed property, pool only, EINVAL/EPERM. */
    setup();injected_property="1:22:first";pin_guest_thread();assert(core_abandoned && !core_inject_left);
    coarse_ns=core_retry_at;core_refresh_once();pin_guest_thread();assert(!core_abandoned);
    injected_property="2:1:second";core_refresh_once();assert(core_inject_left==2);
    coarse_ns+=2000000000ull;pin_guest_thread();assert(core_abandoned && core_inject_left==1);
    coarse_ns=core_retry_at;core_refresh_once();pin_guest_thread();assert(core_abandoned && !core_inject_left);
    coarse_ns=core_retry_at;core_refresh_once();pin_guest_thread();assert(!core_abandoned);
    /* Learned auto has exactly the same recovery path as forced pool. */
    setup();core_option="auto";affinity_error=1;
    for(unsigned i=0;i<30;++i){coarse_ns+=10000000ull;pin_guest_thread();}
    assert(core_abandoned && game_thread_fights.sticky && core_retry_failures==1);
    affinity_error=0;coarse_ns=core_retry_at;core_refresh_once();pin_guest_thread();assert(!core_abandoned);
    setup();core_option="off";injected_property="2:22:off";pin_guest_thread();
    assert(!core_fight_mode_value && !core_abandoned && !monitor_creates && core_inject_left==2 && applied_mask==0x80);
    setup();environment="none";injected_property="2:22:none";pin_guest_thread();
    assert(!core_pinning_enabled && !set_calls && !monitor_creates && core_inject_left==2);
    /* Count healthy-path work with a fixed clock; do not infer wall-time savings. */
    setup();pin_guest_thread();
    pins=set_calls;unsigned gets=get_calls,locks=lock_calls,clocks=clock_calls,cpus=cpu_queries;
    for(unsigned i=0;i<10000;++i)pin_guest_thread();
    assert(set_calls==pins && get_calls-gets==39 && lock_calls-locks==39 && clock_calls-clocks==20000 && cpu_queries-cpus==1);
    printf("Healthy fight+lazy / 10000 acquisitions: locks=%u getaffinity=%u setaffinity=%u clocks=%u getcpu=%u\n",
           lock_calls-locks,get_calls-gets,set_calls-pins,clock_calls-clocks,cpu_queries-cpus);
    void_pin_renewal_lazy(0);pins=set_calls;gets=get_calls;locks=lock_calls;clocks=clock_calls;cpus=cpu_queries;
    for(unsigned i=0;i<10000;++i)pin_guest_thread();
    assert(set_calls-pins==10000 && get_calls-gets==20000 && lock_calls-locks==10000 && clock_calls-clocks==10000 && cpu_queries==cpus);
    printf("Healthy fight, lazy off / 10000 acquisitions: locks=%u getaffinity=%u setaffinity=%u clocks=%u getcpu=%u\n",
           lock_calls-locks,get_calls-gets,set_calls-pins,clock_calls-clocks,cpu_queries-cpus);
    puts("PASS production core recovery: fast fallback, cooldown/backoff, recovery/epoch, repeated denial, lifecycle, clipping/readback, empty pool, restore denial, QA injection");
    return 0;
}
'''


class CoreRecoveryTest(unittest.TestCase):
    def test_resolved_native_and_java_classification(self):
        source = (ROOT / 'android/host/perf_diag.c').read_text(encoding='utf8')
        configure = body(source, 'static void configure(')
        configure = configure[:configure.index('    void_diag_on =')] + '\n}'
        getter = body(source, 'int void_perf_hyperos_classification(')
        fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "perf_diag.h"
#define PROP_VALUE_MAX 92
#define atomic_store_explicit(p,v,o) (*(p)=(v))
#define atomic_load_explicit(p,o) (*(p))
static int resolved_hyperos=-1,hyperos_native,hyperos_any;
static unsigned perf_options;
static char java_info[1024],inject_file[1024];
static const char *os_name="",*os_code="";
void void_port_set_display_rate(float hz) {(void)hz;}
static int __system_property_get(const char *key,char *value) {
    strcpy(value,strstr(key,"name") ? os_name : os_code);return (int)strlen(value);
}
/* ACTUAL */
int main(void) {
    assert(void_perf_hyperos_classification()==-1);
    os_name=NAME;os_code=CODE;
    configure(OPTIONS,NULL,60,NULL);
    assert(void_perf_hyperos_classification()==EXPECTED);
    configure(PERF_OPT_HYPEROS,NULL,60,NULL); /* Activity recreation cannot change the classification. */
    assert(void_perf_hyperos_classification()==EXPECTED);
    puts("PASS resolved HyperOS classification, native + Java, unknown before configure");
    return 0;
}
'''.replace('/* ACTUAL */', getter + '\n' + configure)
        for label, name, code, options, expected in (
                ('native_name', 'OS2.0', '', '0', 1), ('native_code', '', '2', '0', 1),
                ('java', '', '', 'PERF_OPT_HYPEROS', 1), ('other', '', '', '0', 0)):
            flags = (f'/DNAME="{name}"', f'/DCODE="{code}"',
                     f'/DOPTIONS={options}', f'/DEXPECTED={expected}')
            compile_probe('core_os_' + label, fixture, {}, extra_flags=flags)

    def test_competing_guest_threads(self):
        source = harness()
        source = source[:source.index('int main(void) {')]
        # Native Windows threads and mutexes exercise the same publication and
        # TLS rules; the normal guest machine serializes these callers further.
        source = '#include <windows.h>\n#undef near\n' + source
        replacements = {
            'static cpu_set_t big_cores, applied_mask;':
                'static cpu_set_t big_cores; static __declspec(thread) cpu_set_t applied_mask;',
            'static cpu_set_t t_pin_observed, native_worker_original_mask;':
                'static __declspec(thread) cpu_set_t t_pin_observed; static cpu_set_t native_worker_original_mask;',
            'static int t_pin_observed_valid, native_worker_original_valid, core_fight_line_ready;':
                'static __declspec(thread) int t_pin_observed_valid; static int native_worker_original_valid, core_fight_line_ready;',
            'static unsigned core_epoch=1, t_core_epoch, t_core_acquires;':
                'static unsigned core_epoch=1; static __declspec(thread) unsigned t_core_epoch, t_core_acquires;',
            'core_summary_since, t_pin_lifecycle;':
                'core_summary_since; static __declspec(thread) uint64_t t_pin_lifecycle;',
            'static int t_pin_attempted, t_pin_failed, simulated_cpu=7;':
                'static __declspec(thread) int t_pin_attempted, t_pin_failed; static int simulated_cpu=7;',
            'static int lock_depth, affinity_error, affinity_query_error, mlock, mcond;':
                'static __declspec(thread) int lock_depth; static int affinity_error, affinity_query_error, mlock, mcond;',
            'static int *locked_mutex;': 'static __declspec(thread) int *locked_mutex;',
            'static int t_slot=-1,registered,checked_calls,checked_rc=99,wait_dones,owner_begins,owner_ends;':
                'static __declspec(thread) int t_slot=-1; static int registered,checked_calls,checked_rc=99,wait_dones,owner_begins,owner_ends;',
            '#define __thread\n': '#define __thread __declspec(thread)\n',
            '++lock_calls;assert(!lock_depth++);':
                'EnterCriticalSection(&policy_mutex);InterlockedIncrement((volatile LONG *)&lock_calls);assert(!lock_depth++);',
            'locked_mutex=NULL;}': 'locked_mutex=NULL;LeaveCriticalSection(&policy_mutex);}',
            '++clock_calls;': 'InterlockedIncrement((volatile LONG *)&clock_calls);',
        }
        for old, new in replacements.items():
            self.assertIn(old, source)
            source = source.replace(old, new)
        source = source.replace('static void pthread_mutex_lock(',
                                'static CRITICAL_SECTION policy_mutex;\nstatic void pthread_mutex_lock(')
        # Replace the single-thread fixture's atomic mocks with Windows atomics.
        lines = [line for line in source.splitlines() if not line.startswith('#define atomic_')]
        atomics = r'''
static uint64_t load64(volatile void *p) {return (uint64_t)InterlockedCompareExchange64((volatile LONG64 *)p,0,0);}
static uint32_t load32(volatile void *p) {return (uint32_t)InterlockedCompareExchange((volatile LONG *)p,0,0);}
static void store64(volatile void *p,uint64_t v) {InterlockedExchange64((volatile LONG64 *)p,(LONG64)v);}
static void store32(volatile void *p,uint64_t v) {InterlockedExchange((volatile LONG *)p,(LONG)v);}
#define atomic_load(p) _Generic(*(p),uint64_t:load64,default:load32)(p)
#define atomic_load_explicit(p,o) atomic_load(p)
#define atomic_store(p,v) _Generic(*(p),uint64_t:store64,default:store32)(p,v)
#define atomic_store_explicit(p,v,o) atomic_store(p,v)
#define atomic_fetch_add_explicit(p,v,o) ((unsigned)InterlockedExchangeAdd((volatile LONG *)(p),(LONG)(v)))
static int exchange64(uint64_t *p,uint64_t *expected,uint64_t v) {
    uint64_t old=(uint64_t)InterlockedCompareExchange64((volatile LONG64 *)p,(LONG64)v,(LONG64)*expected);
    if(old==*expected)return 1;*expected=old;return 0;
}
#define atomic_compare_exchange_strong_explicit(p,e,v,o,f) exchange64(p,e,v)
'''
        source = '\n'.join(lines).replace('#define PROP_VALUE_MAX 92', atomics + '\n#define PROP_VALUE_MAX 92')
        source += SCENARIOS[:SCENARIOS.index('int main(void) {')]
        source += r'''
static HANDLE start_event;
static DWORD WINAPI contender(LPVOID ignored) {
    (void)ignored;t_slot=1;applied_mask=255;
    assert(WaitForSingleObject(start_event,5000)==WAIT_OBJECT_0);
    pin_guest_thread();
    assert(t_core_epoch==atomic_load(&core_epoch));
    return 0;
}
static void race(void) {
    HANDLE threads[8];start_event=CreateEvent(NULL,TRUE,FALSE,NULL);assert(start_event);
    for(unsigned i=0;i<8;++i){threads[i]=CreateThread(NULL,0,contender,NULL,0,NULL);assert(threads[i]);}
    SetEvent(start_event);assert(WaitForMultipleObjects(8,threads,TRUE,5000)==WAIT_OBJECT_0);
    for(unsigned i=0;i<8;++i)CloseHandle(threads[i]);CloseHandle(start_event);
}
int main(void) {
    InitializeCriticalSection(&policy_mutex);
    setup();fail();coarse_ns=core_retry_at;core_refresh_once();
    unsigned pins=set_calls,failures=core_retry_failures,epoch=core_epoch;
    race();assert(core_abandoned && core_retry_failures==failures+1 && set_calls==pins+9);
    assert(core_epoch==epoch+1 && !core_retry_ready);
    reject_mask=0;coarse_ns=core_retry_at;core_refresh_once();pins=set_calls;epoch=core_epoch;
    race();assert(!core_abandoned && set_calls==pins+8 && core_epoch==epoch+1 && !core_retry_ready);
    DeleteCriticalSection(&policy_mutex);
    puts("PASS 8 concurrent guest threads: one denied trial/global cooldown; one validated promotion/epoch");
    return 0;
}
'''
        compile_probe('core_recovery_concurrent', source, {})

    def test_recovery_state_machine(self):
        source = harness()
        source = source[:source.index('int main(void) {')] + SCENARIOS
        for edition in ('toe', 'legacy'):
            compile_probe('core_recovery_' + edition, source, {}, extra_flags=(
                () if edition == 'toe' else ('/DHOMM5_LEGACY_UI',)))

    def test_original_hyperos_and_unknown_fixtures(self):
        for classification in (-1, 1):
            source = harness().replace('classification=-1', f'classification={classification}')
            source = source.replace('injected_property=""', 'injected_property="999:22:inert"')
            source = source.replace('    puts("PASS guest acquire/reentry',
                                    '    assert(!property_calls && !core_recovering && !core_retry_ready);\n'
                                    '    puts("PASS guest acquire/reentry')
            compile_probe('core_recovery_unchanged_' + str(classification), source, {})


if __name__ == '__main__':
    unittest.main()
