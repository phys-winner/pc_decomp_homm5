"""Execute producer caches and bounded worker completion with production helpers."""
import ast
import re
import unittest
from test_static_tls import ROOT, compile_probe
from test_fmod_stream import COMPILER
from test_d3d_lifecycle import function


def fixture(filename, method):
    tree = ast.parse((ROOT / 'tests' / filename).read_text(encoding='utf8'))
    node = next(n for n in ast.walk(tree) if isinstance(n, ast.FunctionDef) and n.name == method)
    return next(ast.literal_eval(n.value) for n in ast.walk(node)
                if isinstance(n, ast.Assign) and isinstance(n.value, ast.Constant)
                and any(isinstance(t, ast.Name) and t.id == 'harness' for t in n.targets))


class GpuwaitTest(unittest.TestCase):
    def test_worker_watch_completion_lifetime_and_latency_bounds(self):
        header = (ROOT / 'android/render/h5r_gles_async.h').read_text(encoding='utf8')
        base = fixture('test_gles_async_resources.py', 'test_worker_lifetimes_and_fallback')
        base = base[:base.index('int main(void) {')].replace('#include "wrapper.h"', '')
        base = base.replace('static unsigned next_name, generated, deleted, fences, deleted_sync;',
                            'static unsigned next_name, generated, deleted, fences, deleted_sync, probes;')
        base = base.replace('(void)flags;(void)timeout;', '(void)flags;(void)timeout;')
        base = base.replace('return timeout && !ns ?', '++probes;return timeout && !ns ?')
        main = r'''
static void background(void) {worker=1;h5q_background_poll();worker=0;}
int main(void) {
    h5q_event_watch_legacy=1; /* Preserve coverage of the eager A/B reference. */
    h5q_event *events[130];timeout=1;
    for(unsigned i=0;i<20;++i) {events[i]=h5q_event_new();h5q_event_issue(events[i]);}
    drain();assert(h5q_event_watch_count==20 && h5q_background_pending());
    unsigned before=probes;background();assert(probes-before==8);
    for(unsigned i=0;i<20;++i) assert(!atomic_load(&events[i]->completed) && atomic_load(&events[i]->refs)==2);
    timeout=0;
    for(unsigned i=0;i<3;++i) background();
    assert(!h5q_event_watch_count && !h5q_background_pending());
    for(unsigned i=0;i<20;++i) {
        assert(atomic_load(&events[i]->completed)==events[i]->issued); /* No GetData was needed. */
        h5q_event_destroy(events[i]);
    }
    drain();assert(deleted_sync==fences);
    h5q_event *e=h5q_event_new();timeout=1;h5q_event_issue(e);drain();
    h5q_event_issue(e); /* Reissue is queued; the older fence may signal first. */
    timeout=0;background();assert(atomic_load(&e->completed)==1 && !h5q_event_ready(e));
    timeout=1;drain();assert(atomic_load(&e->completed)==1 && e->generation==2);
    timeout=0;background();assert(h5q_event_ready(e) && atomic_load(&e->completed)==2);
    timeout=1;h5q_event_issue(e);drain();h5q_event_destroy(e);drain();
    assert(!h5q_event_watch_count && deleted_sync==fences);
    /* A full watch list leaves readiness correct through the demand-poll fallback. */
    for(unsigned i=0;i<130;++i) {events[i]=h5q_event_new();h5q_event_issue(events[i]);}
    drain();assert(h5q_event_watch_count==128 && h5q_event_timing.capacity==2);
    assert(!h5q_event_ready(events[129]));timeout=0;drain();
    assert(h5q_event_ready(events[129]));
    for(unsigned i=0;i<130;++i) h5q_event_destroy(events[i]);
    drain();assert(!h5q_event_watch_count && deleted_sync==fences);
    h5q_event_watch_enabled=0;timeout=1;e=h5q_event_new();h5q_event_issue(e);drain();
    assert(!h5q_background_pending() && !e->watched);h5q_event_destroy(e);drain();
    h5q_event_watch_enabled=1;h5q_event_verbose=1;memset(&h5q_event_timing,0,sizeof h5q_event_timing);
    timeout=1;geometry_clock=100;e=h5q_event_new();h5q_event_issue(e);drain();
    geometry_clock=200;assert(!h5q_event_ready(e));drain();
    geometry_clock=400;timeout=0;background();
    assert(h5q_event_timing.count==1 && h5q_event_timing.issue_low==100 && h5q_event_timing.issue_high==300);
    assert(h5q_event_timing.publication_low==0 && h5q_event_timing.publication_high==200);
    assert(h5q_event_timing.early_get==1 && h5q_event_timing.get_before==200);
    h5q_event_destroy(e);drain();geometry_clock=1000;e=h5q_event_new();h5q_event_issue(e);drain();
    geometry_clock=1500;assert(h5q_event_ready(e));drain();
    assert(h5q_event_timing.count==2 && h5q_event_timing.get_after==500);
    for(unsigned i=0;i<299;++i) h5q_event_frame_report();assert(!logs);
    h5q_event_frame_report();assert(logs==1 && !h5q_event_timing.count);
    h5q_event_destroy(e);drain();
    puts("PASS watch: autonomous signal publication, timeout, bounded round robin, reissue, lifetime, capacity fallback, marker-off path and latency bounds");
    return 0;
}
'''
        compile_probe('gles_gpuwait_events', base + main, {
            'async.h': header, 'h5r_geometry.h': (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf8'),
        }, compiler_override=COMPILER,
           extra_flags=('/clang:-Wno-unused-parameter', '/clang:-Wno-unused-function'))
        queue = (ROOT / 'android/render/h5r_gles_submit.h').read_text(encoding='utf8')
        worker = function(queue, 'static void *h5q_worker(')
        self.assertIn('pthread_cond_timedwait', worker)
        self.assertIn('commands % 32', worker)
        self.assertIn('h5q_background_poll();', worker)

    def test_geometry_mailbox_waits_for_completed_work(self):
        base = fixture('test_gles_async_resources.py', 'test_worker_lifetimes_and_fallback')
        base = base[:base.index('int main(void) {')].replace('#include "wrapper.h"', '')
        main = r'''
int main(void) {
    timeout=1;worker=1;
    h5q_geometry_end args={0};args.producer.generation=3;args.serial=1;args.slot=&h5q_geometry_slots[0];
    h5q_geometry_record(2,123,70000,12000000);h5q_geometry_run_end(&args);
    assert(!atomic_load(&args.slot->ready) && h5q_geometry_pending==1);
    timeout=0;geometry_clock=16000000;h5q_geometry_poll_worker();assert(atomic_load(&args.slot->ready));
    for(unsigned i=2;i<=16;++i) {
        args.slot=&h5q_geometry_slots[(i-1)%8];atomic_store(&args.slot->ready,0);args.serial=i;
        timeout=1;h5q_geometry_record(2,123,70000,12000000);h5q_geometry_run_end(&args);
        assert(!atomic_load(&args.slot->ready));
        timeout=0;geometry_clock=i*16000000ull;h5q_geometry_poll_worker();
        assert(atomic_load(&args.slot->ready));
        assert(!args.slot->frame.invalid && args.slot->frame.completed_ns==16000000); /* one frame, not a mean since the change */
        assert(args.slot->frame.sparse_ns==12000000);
    }
    /* A poll that finds three frames at once: a third of the time each. */
    timeout=1;
    for(unsigned i=17;i<=19;++i) {
        args.slot=&h5q_geometry_slots[(i-1)%8];atomic_store(&args.slot->ready,0);args.serial=i;h5q_geometry_run_end(&args);
    }
    timeout=0;geometry_clock=16*16000000ull+60000000;h5q_geometry_poll_worker();
    for(unsigned i=17;i<=19;++i) {
        h5q_geometry_slot *s=&h5q_geometry_slots[(i-1)%8];
        assert(atomic_load(&s->ready) && !s->frame.invalid && s->frame.completed_ns==20000000);
    }
    /* Two frames had no free slot: serial 22 still means three frames. */
    timeout=1;args.slot=&h5q_geometry_slots[5];atomic_store(&args.slot->ready,0);args.serial=22;h5q_geometry_run_end(&args);
    timeout=0;geometry_clock+=90000000;h5q_geometry_poll_worker();assert(args.slot->frame.completed_ns==30000000);
    /* A new trial after a pause: its first frame has no predecessor, the second one has. */
    geometry_clock+=8000000000ull;
    timeout=1;args.restart=1;args.slot=&h5q_geometry_slots[6];atomic_store(&args.slot->ready,0);args.serial=23;h5q_geometry_run_end(&args);
    timeout=0;h5q_geometry_poll_worker();assert(atomic_load(&args.slot->ready) && args.slot->frame.invalid);
    timeout=1;args.restart=0;args.slot=&h5q_geometry_slots[7];atomic_store(&args.slot->ready,0);args.serial=24;h5q_geometry_run_end(&args);
    timeout=0;geometry_clock+=17000000;h5q_geometry_poll_worker();
    assert(!args.slot->frame.invalid && args.slot->frame.completed_ns==17000000);
    assert(!h5q_geometry_pending && deleted_sync==fences);
    puts("PASS geometry mailbox: no publication before fence signal, time of single, bunched and dropped frames, restart after a pause");
    return 0;
}
'''
        compile_probe('gles_gpuwait_completion', base + main, {
            'async.h': (ROOT / 'android/render/h5r_gles_async.h').read_text(encoding='utf8'),
            'h5r_geometry.h': (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf8'),
        }, compiler_override=COMPILER,
           extra_flags=('/clang:-Wno-unused-parameter', '/clang:-Wno-unused-function'))

    def test_driver_queue_sleep_is_not_cpu_allocation_cost(self):
        base = fixture('test_gles_async_resources.py', 'test_worker_lifetimes_and_fallback')
        base = base[:base.index('int main(void) {')]
        base = base.replace('geometry_clock+=200;geometry_cpu_clock+=200;',
                            'geometry_clock+=12000000;geometry_cpu_clock+=200000;')
        queue = (ROOT / 'android/render/h5r_gles_submit.h').read_text(encoding='utf8')
        record = re.search(r'typedef struct \{[^\n]*\} h5q_args_glDrawElements;', queue).group()
        wrapper = function(queue, 'static void h5q_glGenTextures(') + '\n' + record + '\n'
        wrapper += function(queue, 'static void h5q_run_glDrawElements(') + '\n'
        wrapper += function(queue, 'static void h5q_glDrawElements(')
        main = r'''
int main(void) {
    h5q_geometry_draw_kind=2;h5q_geometry_draw_span=70000;
    h5q_glDrawElements(4,123,2,(const void *)64);h5q_geometry_draw_kind=0;drain();
    assert(geometry_clock==12000000 && h5q_geometry_totals.sparse_ns==200000);
    assert(h5q_geometry_totals.sparse_draws==1);
    puts("PASS driver timing: 12 ms queued GPU sleep contributes only 0.2 ms CPU work, not a false CPU gather gain");
    return 0;
}
'''
        compile_probe('gles_gpuwait_driver_cpu', base + main, {
            'async.h': (ROOT / 'android/render/h5r_gles_async.h').read_text(encoding='utf8'),
            'wrapper.h': wrapper, 'h5r_geometry.h': (ROOT / 'android/render/h5r_geometry.h').read_text(encoding='utf8'),
        }, compiler_override=COMPILER,
           extra_flags=('/clang:-Wno-unused-parameter', '/clang:-Wno-unused-function'))

    def test_whole_dirty_pages(self):
        from test_gles_geometry import GeometryPolicyTest
        objects = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
        draw = (ROOT / 'android/render/h5r_draw.c').read_text(encoding='utf8')
        from h5r_dirty_helpers import BUILTINS
        helpers = BUILTINS + '#define BUFFER_PAGE_SIZE 4096u\n'
        for signature in ('static uint32_t buffer_page_words(', 'static uint64_t buffer_page_mask(',
                          'static void buffer_dirty_pages(', 'static uint32_t buffer_next_page(',
                          'static uint32_t buffer_consume_run(', 'static void buffer_flush_all(', 'void h5r_buffer_flush(',
                          'static void buffer_pages_start(', 'void h5r_buffer_mark('):
            helpers += function(objects, signature) + '\n'
        helpers += function(draw, 'static int stream_range(') + '\n' + function(draw, 'static void flush_streams(')
        base = fixture('test_gles_geometry.py', 'test_dirty_pages_survive_mode_changes')
        base = base[:base.index('int main(void) {')]
        main = r'''
int main(void) {
    {
        memset(cpu,0,sizeof cpu);memset(gpu,0,sizeof gpu);writes=discards=notifications=0;
        h5r_device d={0};d.be=&h5r_gles_backend;
        h5r_buffer b={0};b.dev=&d;b.size=sizeof cpu;b.shadow=cpu;b.span_tracked=1;b.dirty_lo=UINT32_MAX;
        buffer_pages_start(&b);assert(b.page_count==4);
        memset(cpu+10,1,16);h5r_buffer_mark(&b,10,26);
        memset(cpu+4096+30,2,20);h5r_buffer_mark(&b,4096+30,4096+50);
        memset(cpu+12290,3,10);h5r_buffer_mark(&b,12290,12300);
        h5r_buffer_flush(&b,0,b.size);
        assert(!memcmp(cpu,gpu,sizeof cpu) && !b.dirty_page_count);
        assert(d.upload_bytes==8209u && writes==2u);
        d.upload_bytes=0;writes=0;
        memset(cpu+4090,5,12);h5r_buffer_mark(&b,4090,4102);h5r_buffer_flush(&b,0,b.size);
        assert(d.upload_bytes==8192u && writes==1 && !memcmp(cpu,gpu,sizeof cpu));
        d.upload_bytes=0;writes=0;
        memset(cpu+12,6,4);h5r_buffer_mark(&b,12,16);memset(cpu+14,7,6);h5r_buffer_mark(&b,14,20);
        h5r_buffer_flush(&b,0,b.size);assert(d.upload_bytes==4096u && writes==1);
        assert(!memcmp(cpu,gpu,sizeof cpu));
        memset(cpu+20,8,2);h5r_buffer_mark(&b,20,22);memset(cpu+4200,9,3);h5r_buffer_mark(&b,4200,4203);
        h5r_buffer_flush(&b,0,4096);assert(b.dirty_page_count==1);
        h5r_buffer_flush(&b,4096,8192);assert(!b.dirty_page_count && !memcmp(cpu,gpu,sizeof cpu));
        b.discard_pending=1;h5r_buffer_mark(&b,0,b.size);h5r_buffer_flush(&b,0,b.size);
        assert(discards==1 && !memcmp(cpu,gpu,sizeof cpu));
        free(b.dirty_pages);
    }
    puts("PASS whole dirty pages: small writes, overlap union, contiguous cross-page merge, pending pages, partial final page, DISCARD");
    return 0;
}
'''
        compile_probe('gles_gpuwait_dirty_edges', base + main, {'dirty.h': helpers})

