"""Exercise the actual ToE replay adapter against native inflate failure prefixes."""
from pathlib import Path
import random
import sys
import unittest
import zlib
from test_static_tls import ROOT, compile_probe
from test_zlib_native import HARNESS

MAIN = r'''
static void fresh(void) {
    reset(compressed,sizeof compressed,15);begin(15);
    MEM32(STREAM)=DATA_IN;MEM32(STREAM+4)=input_size;
}
int main(void) {
    HMODULE dll=LoadLibraryA(ZLIB_DLL);assert(dll);
    load_proc(dll,"inflateBackInit_",&dll_init,sizeof dll_init);
    load_proc(dll,"inflateBack",&dll_back,sizeof dll_back);
    load_proc(dll,"inflateBackEnd",&dll_end,sizeof dll_end);
    dispatch[0]=old_init;dispatch[1]=old_back;dispatch[2]=old_end;
    dispatch[3]=old_back;dispatch[4]=old_back;void_zlib_init();
    back_trace=0;back_cache_mode=1;
    fresh();assert(run()==Z_STREAM_END && !input_calls);unsigned chunks=output_calls;end();
    fresh();assert(run()==Z_STREAM_END && !input_calls);end();
    assert(back_cache && back_cache->chunk_count==chunks && chunks>=4 && back_cache_stats.stores==1);
    back_cached *record=back_cache;
    uint32_t next,avail,msg,calls,used;unsigned char window[32768],output[100000];
    /* A cached success and every failure prefix, including the final callback.
     * Failed callbacks mutate both guest window and compressed guest input:
     * recovery must use private cached input/window and never replay effects. */
    for(unsigned failure=0;failure<=chunks;++failure) {
        fail_chunk=failure;
        back_cache_mode=0;fresh();output_error=failure<chunks?UINT32_MAX:0;
        int oracle=run();next=MEM32(STREAM);avail=MEM32(STREAM+4);msg=MEM32(STREAM+24);
        calls=output_calls;used=output_used;memcpy(window,GPTR(WINDOW),sizeof window);
        memcpy(output,GPTR(OUTPUT),used);end();
        back_cache_mode=1;fresh();output_error=failure<chunks?UINT32_MAX:0;
        try_reenter=1;evict_on_callback=1;
        assert(run()==oracle);
        assert(MEM32(STREAM)==next && MEM32(STREAM+4)==avail && MEM32(STREAM+24)==msg);
        assert(output_calls==calls && output_used==used && !memcmp(output,GPTR(OUTPUT),used));
        assert(!memcmp(window,GPTR(WINDOW),sizeof window));
        assert(!try_reenter && !input_calls && streams && !streams->busy);
        assert(back_cache==record && !record->pins);
        if(failure<chunks) {
            /* The same stream can perform a real inflate after replay failure. */
            memcpy(GPTR(DATA_IN),compressed,sizeof compressed);
            MEM32(STREAM)=DATA_IN;MEM32(STREAM+4)=input_size;
            output_used=output_calls=input_calls=0;output_error=0;back_cache_mode=0;
            assert(run()==Z_STREAM_END && output_used==sizeof expected);
            assert(!memcmp(GPTR(OUTPUT),expected,sizeof expected));
        }
        end();
    }
    assert(back_cache_stats.hits==chunks+1 && back_cache_stats.replay_failures==chunks);
    /* Recovery initialization fails BEFORE guest effects: normal native inflate
     * handles the call, including failure, without counting a replay hit. */
    fresh();fail_native=1;output_error=UINT32_MAX;fail_chunk=1;
    assert(run()==Z_BUF_ERROR && output_calls==2 && !streams->busy);fail_native=0;end();
    assert(back_cache_stats.hits==chunks+1);
    fresh();fail_private=1;output_error=UINT32_MAX;fail_chunk=0;
    assert(run()==Z_BUF_ERROR && output_calls==1 && !streams->busy);fail_private=0;end();
    assert(back_cache_stats.hits==chunks+1);
    /* Check-mode also borrows its hit across arbitrary guest callbacks. */
    back_cache_mode=2;fresh();output_error=0;evict_on_callback=1;
    assert(run()==Z_STREAM_END && !record->pins && !back_cache_stats.mismatches);end();
    while(back_cache) { back_cached *old=back_cache;back_cache=old->next;back_cached_free(old); }
    assert(!back_cache_bytes && !host_live && !native_live && !streams && releases==reacquires);
    puts("PASS actual ToE replay: success, every callback failure prefix, metadata/window/output identity, callback mutations, reentry pins, eviction pins, init failure, check mode and cleanup");
    return 0;
}
'''


class ZlibReplayTest(unittest.TestCase):
    def test_failure_prefix_metadata_and_lifetimes(self):
        dll = Path(sys.executable).parent / "DLLs/zlib1.dll"
        self.assertTrue(dll.is_file())
        expected = random.Random(63103).randbytes(100000)
        compressor = zlib.compressobj(6, wbits=-15)
        packed = compressor.compress(expected) + compressor.flush() + b"\xcc\xdd"
        fixtures = "\n".join("static const unsigned char " + name + "[]={" +
                             ",".join(map(str, data)) + "};"
                             for name, data in (("expected", expected), ("compressed", packed)))
        fixtures += '\n#define ZLIB_DLL "' + dll.as_posix() + '"\n'
        harness = HARNESS[:HARNESS.index('int main(void)')]
        harness = harness.replace('static int try_reenter;',
                                  'static int try_reenter,evict_on_callback; static uint32_t fail_chunk;\n'
                                  'static size_t cache_budget=64u<<20;')
        # The source header needs cache_budget declared before it is included.
        harness = harness.replace('static size_t cache_budget=64u<<20;', '')
        harness = harness.replace('#include "actual_zlib_native.h"',
                                  'static size_t cache_budget=64u<<20;\n'
                                  'static int fail_private;\n'
                                  'static void *test_malloc(size_t size) { '
                                  'return fail_private && size==32768 ? NULL : malloc(size); }\n'
                                  '#define malloc test_malloc\n#include "actual_zlib_native.h"\n#undef malloc')
        harness = harness.replace('assert(!streams && !native_live && !host_live);',
                                  'assert(!streams && !native_live);')
        harness = harness.replace('&& !native_live && !host_live && guest_frees',
                                  '&& !native_live && guest_frees')
        harness = harness.replace('&& native_live == 1 && host_live == 1', '&& native_live == 1')
        harness = harness.replace('if (output_error) return output_error;', r'''
    if(evict_on_callback) {
        size_t budget=cache_budget;cache_budget=0;back_cache_trim();cache_budget=budget;
        assert(back_cache && back_cache->pins);evict_on_callback=0;
    }
    if(output_error && output_calls==fail_chunk+1) {
        MEM8(args[1]+args[2]-1)^=0x5A;MEM8(DATA_IN)^=0x40;return output_error;
    }
''')
        source = (ROOT / 'android/host/zlib_native.c').read_text()
        source = source.replace('#include "host.h"', '').replace('#include "native_mode.h"', '')
        source = source.replace('#define BACK_CACHE_BUDGET (64u << 20)', '#define BACK_CACHE_BUDGET cache_budget')
        source = source.replace('#include <unistd.h>',
                                '#include <io.h>\n#define F_OK 0\n#define access _access\n#define CLOCK_MONOTONIC 1\n'
                                'static int clock_gettime(int id,struct timespec *t) '
                                '{ (void)id;return timespec_get(t,TIME_UTC)?0:-1; }\n')
        stubs = r'''
int h5z_deflate_init(h5z_stream **s,int a,int b,int c,int d,int e)
{ (void)a;(void)b;(void)c;(void)d;(void)e;*s=NULL;return -2; }
int h5z_deflate(h5z_stream *s,h5z_io *i,int f) { (void)s;(void)i;(void)f;return -2; }
int h5z_deflate_end(h5z_stream *s) { (void)s;return -2; }
'''
        source += stubs + (ROOT / 'android/host/zlib_adler_native.c').read_text()
        compile_probe('zlib_replay', harness + MAIN,
                      {'actual_zlib_native.h': source, 'fixtures.h': fixtures},
                      ['/I' + str(ROOT / 'reference/zlib'), '/wd4701'])


if __name__ == '__main__':
    unittest.main()
