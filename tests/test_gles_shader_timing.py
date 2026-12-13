"""Exercise production compile/link diagnostics on the real shader-cache host harness."""
import unittest
import sys
from test_static_tls import ROOT, compile_probe
from test_d3d_lifecycle import function
from test_gles_program_cache import HARNESS, DIRENT
sys.path.insert(0, str(ROOT / "tools"))
from port_patches import legacy_ui_branch


class GlesShaderTimingTest(unittest.TestCase):
    def test_all_editions(self):
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                source = (ROOT / 'android/render/h5r_gles.c').read_text(encoding='utf-8')
                if edition != 'toe':
                    source = legacy_ui_branch(source.encode(), True).decode()
                types = source[source.index('typedef struct gl_stage {'):source.index('typedef struct gl_query')]
                programs = source[source.index('static const char *program_source('):source.index('/* ------------------------------------------------------------- uniforms */')]
                harness = HARNESS.replace('/*TYPES*/', types).replace('/*PROGRAMS*/', programs)
                harness = harness.replace('/*LINK_PROGRAM*/', function(source, 'static GLuint link_program('))
                harness = harness.replace('static uint64_t test_clock(void) {static uint64_t n;return ++n;}',
                    'static uint64_t ticks;static uint64_t test_clock(void) {ticks+=100;return ticks;}')
                harness = harness.replace('#define LOGGL(...) ((void)0)', r'''#include <stdarg.h>
static char last_timing_call[512];static unsigned timing_logs;
static void test_log(const char *format,...) {
 if (!strncmp(format,"shader-timing op=",17)) {
  va_list ap;va_start(ap,format);vsnprintf(last_timing_call,sizeof last_timing_call,format,ap);va_end(ap);++timing_logs;
 }
}
#define LOGGL(...) test_log(__VA_ARGS__)''')
                harness = harness.replace('assert(sync);queued_timing_run(data);',
                    'assert(sync);h5gl_timing_identity saved=h5gl_timing_key;'
                    'h5gl_timing_context(999,999,999);ticks+=50000;queued_timing_run(data);'
                    'ticks+=50000;h5gl_timing_key=saved;')
                # Run existing disabled diagnostics paths (including failure and cache fallback),
                # then test exact deltas, identities, frame and cache hit behavior with verbose on.
                checks = r'''
 assert(ticks==0 && h5gl_timing.count==0 && h5gl_timing.total_ns==0 && timing_logs==0);
 new_process();void_verbose=1;G.frame=73;
 uint64_t count=h5gl_timing.count;
 GLuint timed=link_program("timed-vs","timed-ps");assert(timed);
 assert(h5gl_timing.count==count+3 && h5gl_timing.total_ns==300 && h5gl_timing.longest_ns==100);
 assert(h5gl_timing_key.frame==73);
 h5pc_hash expected=h5pc_key("timed-vs","timed-ps");
 assert(h5gl_timing_key.a==expected.a && h5gl_timing_key.b==expected.b);
 assert(ticks==600);
 assert(link_program("timed-vs","timed-ps"));assert(ticks==600 && h5gl_timing.count==count+3);
 fail_link=1;assert(!link_program("bad-vs","bad-ps"));assert(h5gl_timing.count==count+6);
 fail_link=0;fail_compile=1;assert(!link_program("failed-vs","failed-ps"));assert(h5gl_timing.count==count+8);
 fail_compile=0;
 h5q_active=1;h5pc.enabled=0;new_process();h5pc.enabled=0;
 G.frame=99;uint64_t before_calls=h5gl_timing.count;
 assert(program_get(&d,&draw));assert(h5gl_timing.count==before_calls+3 && h5gl_timing_key.frame==99);
 assert(strstr(last_timing_call,"frame=99 wall_ns=100"));assert(!strstr(last_timing_call,"frame=999"));
 uint64_t before_ticks=ticks;assert(program_get(&d,&draw));assert(ticks==before_ticks);
 h5q_active=0;void_verbose=0;assert(link_program("off-vs","off-ps"));assert(ticks==before_ticks);
 assert(h5gl_timing.total_ns==h5gl_timing.count*100 && timing_logs==h5gl_timing.count);
 h5pc_path(expected,other);assert(!_unlink(other));
 puts("PASS timing: off has zero clock reads; VS/PS/link, cache hits, failures, pair key, frame and summaries");
'''
                harness = harness.replace(' h5pc_report();reset_programs();', checks + ' h5pc_report();reset_programs();')
                name = 'gles_shader_timing_' + edition
                compile_probe(name, harness, {
                    'cache.h': (ROOT / 'android/render/h5r_gl_program_cache.h').read_text(encoding='utf8'),
                    'timing.h': (ROOT / 'android/render/h5r_gles_timing.h').read_text(encoding='utf8'),
                    'dirent.h': DIRENT,
                    'unistd.h': '#include <io.h>\n#include <process.h>\n#define access _access\n#define unlink _unlink\n#define getpid _getpid\n#define F_OK 0\n',
                }, extra_flags=('/I' + str(ROOT / 'build/tests' / name),))


if __name__ == '__main__':
    unittest.main()

