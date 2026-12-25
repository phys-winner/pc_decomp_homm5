"""Exercise demand arming, coalescing and generation/lifetime transitions."""
import unittest
from test_static_tls import ROOT, compile_probe
from test_fmod_stream import COMPILER
from test_gles_gpuwait import fixture
from test_d3d_lifecycle import function


class EventWatchTest(unittest.TestCase):
    def test_command_cost_old_new_off(self):
        base = fixture('test_gles_async_resources.py', 'test_worker_lifetimes_and_fallback')
        base = base[:base.index('int main(void) {')].replace('#include "wrapper.h"', '')
        main = r'''
static unsigned scenario(int enabled,int legacy) {
    h5q_event_watch_enabled=enabled;h5q_event_watch_legacy=legacy;timeout=1;
    h5q_event *e=h5q_event_new();h5q_event_issue(e);drain();
    unsigned commands=head;
    for(unsigned i=0;i<1000;++i) {assert(!h5q_event_ready(e));drain();}
    unsigned delta=head-commands;
    h5q_event_destroy(e);drain();assert(!h5q_event_watch_count && !h5q_event_watch_active);
    return delta;
}
int main(void) {
    unsigned old=scenario(1,1), demand=scenario(1,0), off=scenario(0,0);
    assert(old==1000 && demand==1 && off==1000 && !replies && deleted_sync==fences);
    printf("PASS 1000 interleaved GetData misses: old=%u demand=%u off=%u poll commands; zero replies\n",old,demand,off);
    return 0;
}
'''
        compile_probe('gles_event_watch_cost', base + main, {
            'async.h': (ROOT / 'android/render/h5r_gles_async.h').read_text(encoding='utf8'),
            'h5r_geometry.h': (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf8'),
        }, compiler_override=COMPILER,
           extra_flags=('/clang:-Wno-unused-parameter', '/clang:-Wno-unused-function'))

    def test_demand_and_handover(self):
        base = fixture('test_gles_async_resources.py', 'test_worker_lifetimes_and_fallback')
        base = base[:base.index('int main(void) {')].replace('#include "wrapper.h"', '')
        base = base.replace('static unsigned next_name, generated, deleted, fences, deleted_sync;',
                            'static unsigned next_name, generated, deleted, fences, deleted_sync, probes;')
        base = base.replace('if(wait_failed)return GL_WAIT_FAILED;', '++probes;if(wait_failed)return GL_WAIT_FAILED;')
        main = r'''
static void background(void) {worker=1;h5q_background_poll();worker=0;}
int main(void) {
    assert(!h5q_event_watch_legacy && h5q_event_watch_enabled);
    h5q_event *events[130];timeout=1;
    for(unsigned i=0;i<20;++i) {events[i]=h5q_event_new();h5q_event_issue(events[i]);}
    drain();assert(probes==20 && h5q_event_watch_count==20);
    assert(!h5q_event_watch_active && !h5q_background_pending());
    unsigned commands=head, reads=geometry_clock_reads;
    for(unsigned i=0;i<1000;++i) background();
    assert(probes==20 && head==commands && geometry_clock_reads==reads);
    /* A delayed first GetData can complete in one demand command, never arming. */
    timeout=0;assert(!h5q_event_ready(events[0]));drain();
    assert(h5q_event_ready(events[0]) && !events[0]->watched && !h5q_event_watch_active);
    timeout=1;h5q_event *e=events[1];assert(!h5q_event_ready(e));drain();
    assert(e->watch_active && atomic_load(&e->watch_generation)==1);
    assert(h5q_event_watch_active==1 && h5q_background_pending());
    commands=head;reads=geometry_clock_reads;
    for(unsigned i=0;i<10000;++i) assert(!h5q_event_ready(e));
    assert(head==commands && !atomic_load(&e->pending) && geometry_clock_reads==reads);
    unsigned before=probes;background();assert(probes-before==1); /* skip dormant entries */
    h5q_event_issue(e);assert(!h5q_event_ready(e)); /* old watch cannot swallow generation 2 */
    timeout=0;background();assert(atomic_load(&e->completed)==1 && !h5q_event_ready(e));
    timeout=1;drain();assert(e->generation==2 && e->watch_active);
    assert(atomic_load(&e->watch_generation)==2 && h5q_event_watch_active==1);
    commands=head;for(unsigned i=0;i<100;++i) assert(!h5q_event_ready(e));assert(head==commands);
    timeout=0;background();assert(h5q_event_ready(e) && !atomic_load(&e->watch_generation));
    assert(!h5q_event_watch_active && !h5q_background_pending());
    for(unsigned i=0;i<20;++i) h5q_event_destroy(events[i]);
    drain();assert(!h5q_event_watch_count && deleted_sync==fences);
    /* Old poll ahead of reissue must release its pending bit for the new demand. */
    timeout=1;e=h5q_event_new();h5q_event_issue(e);drain();
    assert(!h5q_event_ready(e));h5q_event_issue(e);assert(!h5q_event_ready(e));drain();
    assert(!e->watch_active && !atomic_load(&e->pending));
    assert(!h5q_event_ready(e));drain();assert(e->watch_active && atomic_load(&e->watch_generation)==2);
    h5q_event_destroy(e);drain();assert(!h5q_event_watch_active && !h5q_event_watch_count);
    /* Dormant references still retire and publish failure at device reset. */
    e=h5q_event_new();h5q_event_issue(e);drain();assert(e->watched && !e->watch_active);
    worker=1;h5q_device_reset_worker(NULL);worker=0;
    assert(h5q_event_ready(e)==-1 && !e->sync && !e->watched);
    h5q_event_destroy(e);drain();
    /* Capacity fallback remains demand-driven and never reports false completion. */
    for(unsigned i=0;i<130;++i) {events[i]=h5q_event_new();h5q_event_issue(events[i]);}
    drain();assert(h5q_event_watch_count==128 && !h5q_background_pending());
    for(unsigned i=0;i<130;++i) assert(!h5q_event_ready(events[i]));
    drain();assert(h5q_event_watch_active==128 && !events[129]->watched);
    before=probes;background();assert(probes-before==8);
    timeout=0;assert(!h5q_event_ready(events[129]));drain();assert(h5q_event_ready(events[129]));
    for(unsigned i=0;i<16;++i) background();
    assert(!h5q_event_watch_active && !h5q_background_pending());
    for(unsigned i=0;i<130;++i) h5q_event_destroy(events[i]);
    drain();assert(!h5q_event_watch_count && deleted_sync==fences && !replies);
    /* Off mode preserves the repeated-demand fallback, including no watch retention. */
    h5q_event_watch_enabled=0;timeout=1;e=h5q_event_new();h5q_event_issue(e);drain();
    assert(!h5q_event_ready(e));drain();assert(!e->watched && !atomic_load(&e->watch_generation));
    commands=head;assert(!h5q_event_ready(e) && head==commands+1);drain();
    timeout=0;assert(!h5q_event_ready(e));drain();assert(h5q_event_ready(e));
    h5q_event_destroy(e);drain();assert(deleted_sync==fences);
    puts("PASS demand watch: no unsolicited probes/clocks/wakes; 10000 polls coalesced; dormant fairness; reissue races; reset; capacity; off fallback; no replies or leaked fences");
    return 0;
}
'''
        compile_probe('gles_event_watch', base + main, {
            'async.h': (ROOT / 'android/render/h5r_gles_async.h').read_text(encoding='utf8'),
            'h5r_geometry.h': (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf8'),
        }, compiler_override=COMPILER,
           extra_flags=('/clang:-Wno-unused-parameter', '/clang:-Wno-unused-function'))

    def test_marker_precedence(self):
        source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf8')
        init = function(source, 'static int gl_init(')
        setup = init[init.index('    h5q_event_watch_enabled ='):init.index('    h5q_event_block_enabled =')]
        harness = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
static int off, old, h5q_event_watch_enabled, h5q_event_watch_legacy;
static int gles_pool_marker(const char *name) {
    if(!strcmp(name,"gles-no-event-watch")) return off;
    assert(!strcmp(name,"gles-old-event-watch"));return old;
}
static void init(void) {
''' + setup + r'''
}
int main(void) {
    init();assert(h5q_event_watch_enabled && !h5q_event_watch_legacy);
    old=1;init();assert(h5q_event_watch_enabled && h5q_event_watch_legacy);
    off=1;init();assert(!h5q_event_watch_enabled);
    old=0;init();assert(!h5q_event_watch_enabled);
    puts("PASS markers: demand default, old reference, off overrides old");return 0;
}
'''
        compile_probe('gles_event_watch_markers', harness, {})


if __name__ == '__main__':
    unittest.main()
