"""A new direct GL call must never bypass the context-owning submit thread."""
import re
import sys
import unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
ROOT=Path(__file__).resolve().parents[1]
class SubmitCoverageTest(unittest.TestCase):
    def test_worker_affinity(self):
        from test_d3d_lifecycle import function
        from test_static_tls import compile_probe
        source = (ROOT/'android/render/h5r_gles.c').read_text(encoding='utf8')
        policy = function(source, 'static int gles_online_cpus(') + function(source, 'static void gles_pin_submit(')
        harness = r'''#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
typedef unsigned cpu_set_t;
#define CPU_SETSIZE 8
#define CPU_ZERO(p) (*(p) = 0)
#define CPU_SET(i,p) (*(p) |= 1u << (i))
#define CPU_ISSET(i,p) (*(p) & (1u << (i)))
#define CPU_COUNT(p) (*(p) != 0)
#define LOGGL(...) ((void)printf(__VA_ARGS__))
static cpu_set_t fixture_online = 0xff, allowed = 0xff, applied;
static const char *cpu_list = "0-7\n";
static FILE *cpu_list_file(const char *path, const char *mode) {
    assert(!strcmp(path, "/sys/devices/system/cpu/online") && !strcmp(mode, "r"));
    if (!cpu_list) return NULL;
    FILE *f = tmpfile(); assert(f); fputs(cpu_list, f); rewind(f); return f;
}
#define fopen cpu_list_file
static long fixture_freq[] = {1,1,1,1,2,2,2,3};
static long void_cpu_max_freq(int i) { assert(CPU_ISSET(i, &fixture_online)); return fixture_freq[i]; }
static int sched_setaffinity(int tid, size_t n, const cpu_set_t *p) {
    assert(!tid && n == sizeof *p); applied = *p & fixture_online & allowed; assert(applied); return 0;
}
static int sched_getaffinity(int tid, size_t n, cpu_set_t *p) {
    assert(!tid && n == sizeof *p); *p = applied; return 0;
}
#include "affinity.h"
static void check(cpu_set_t creator, cpu_set_t expected) {
    gles_pin_submit(&creator); assert(applied == expected);
}
int main(void) {
    check(0x80, 0x70); check(0xc0, 0x30); check(0xff, 0xf0);
    check(0, 0xf0); check(0xf0, 0xf0);
    /* Two big cores on the SD730G: share them if both belong to the game. */
    fixture_freq[4] = fixture_freq[5] = 1; fixture_freq[7] = 2;
    check(0xc0, 0xc0); check(0x80, 0x40); check(0xff, 0xc0);
    /* Two highest cores and a slower mid tier: the creator's floor wins. */
    fixture_freq[4] = fixture_freq[5] = 2; fixture_freq[6] = fixture_freq[7] = 3;
    check(0xc0, 0xc0); check(0x80, 0x40);
    fixture_freq[6] = 2;
    allowed = 0xf0; check(0xf0, 0xf0); allowed = 0xff;
    fixture_online = 0xa5; cpu_list = "0,2,5,7"; check(0x80, 0x20);
    cpu_list = NULL; check(0x80, 0x25);
    cpu_list = "0-9"; check(0x80, 0x25);
    cpu_list = "0,2,5,7";
    fixture_freq[5] = -1; check(0x80, 0x25); check(0xa5, 0xa5);
    fixture_freq[5] = fixture_freq[7] = 1; check(0x80, 0x80); check(0xa5, 0xa5);
    fixture_online = 0x80; cpu_list = "7"; check(0x80, 0x80);
    return 0;
}
'''
        compile_probe('gles-submit-affinity', harness, {'affinity.h': policy})

    def test_userdata_markers_and_environment_precedence(self):
        from test_static_tls import compile_probe
        source = (ROOT/'android/render/h5r_gles.c').read_text(encoding='utf8')
        start = source.index('    int submit_override = -1;', source.index('static int gl_init('))
        block = source[start:source.index('    (void)d;', start)]
        harness = r'''#include <assert.h>
#include <stdio.h>
#include <string.h>
#define F_OK 0
static const char *environment, *option, *directory = "/userdata";
static int force_on, force_off, starts;
static const char *void_data_dir(void) { return directory; }
static const char *qa_getenv(const char *name) {
    if (!strcmp(name, "HOMM5_GLES_SUBMIT")) return environment;
    if (!strcmp(name, "PORT_OPTION_GLES_SUBMIT_THREAD")) return option;
    assert(0); return NULL;
}
static int qa_access(const char *path, int mode) {
    assert(mode == F_OK);
    if (!strcmp(path, "/userdata/threaded-submit")) return force_on ? 0 : -1;
    if (!strcmp(path, "/userdata/inline-submit")) return force_off ? 0 : -1;
    assert(0); return -1;
}
static void h5q_start(void) { ++starts; }
#define getenv qa_getenv
#define access qa_access
static const char *decision;
static int configure(void) {
    /* CONFIGURE */
    decision = submit_source;
    return submit_override;
}
int main(void) {
    assert(configure() == -1 && starts == 1 && !strcmp(decision, "default"));
    force_on = 1; assert(configure() == 1 && starts == 2);
    force_off = 1; assert(configure() == 0 && starts == 2);
    force_on = force_off = 0;
    environment = "0"; assert(configure() == 0 && starts == 2);
    environment = "1"; assert(configure() == 1 && starts == 3);
    force_off = 1; assert(configure() == 0 && starts == 3);
    force_off = 0; force_on = 1;
    environment = "0"; assert(configure() == 1 && starts == 4);
    force_on = 0; environment = "invalid";
    assert(configure() == -1 && starts == 5);
    directory = NULL; environment = "1";
    assert(configure() == 1 && starts == 6);
    return 0;
}
'''.replace('    /* CONFIGURE */', block)
        compile_probe('gles-submit-markers', harness, {})

    def test_automatic_default_and_explicit_overrides(self):
        from test_d3d_lifecycle import function
        from test_static_tls import compile_probe
        source = (ROOT/'android/render/h5r_gles.c').read_text(encoding='utf8')
        policy = function(source, 'static int gles_submit_enabled(')
        harness = r'''#include <assert.h>
#include "submit_policy.h"
int main(void) {
    /* Explicit overrides always win over the automatic setting. */
    assert(!gles_submit_enabled(0, -1));
    assert(gles_submit_enabled(1, -1));
    assert(gles_submit_enabled(0, 1));
    assert(gles_submit_enabled(1, 1));
    assert(!gles_submit_enabled(0, 0));
    assert(!gles_submit_enabled(1, 0));
    return 0;
}
'''
        compile_probe('gles-submit-policy', harness, {'submit_policy.h': policy})
        # Both legacy editions share the override precedence.
        legacy = harness
        compile_probe('gles-submit-policy-legacy', legacy, {'submit_policy.h': policy}, extra_flags=('/DHOMM5_LEGACY_UI',))

    def test_launcher_option_and_legacy_gate(self):
        from test_static_tls import compile_probe
        source = (ROOT/'android/render/h5r_gles.c').read_text(encoding='utf8')
        start = source.index('    int submit_override = -1;', source.index('static int gl_init('))
        block = source[start:source.index('    (void)d;', start)]
        harness = r'''#include <assert.h>
#include <stdio.h>
#include <string.h>
#define F_OK 0
static const char *environment, *option, *directory = "/userdata";
static int force_on, force_off, starts;
static const char *void_data_dir(void) { return directory; }
static const char *qa_getenv(const char *name) {
    if (!strcmp(name, "HOMM5_GLES_SUBMIT")) return environment;
    if (!strcmp(name, "PORT_OPTION_GLES_SUBMIT_THREAD")) return option;
    assert(0); return NULL;
}
static int qa_access(const char *path, int mode) {
    assert(mode == F_OK);
    if (!strcmp(path, "/userdata/threaded-submit")) return force_on ? 0 : -1;
    if (!strcmp(path, "/userdata/inline-submit")) return force_off ? 0 : -1;
    assert(0); return -1;
}
static void h5q_start(void) { ++starts; }
#define getenv qa_getenv
#define access qa_access
static const char *decision;
static int configure(void) {
    /* CONFIGURE */
    decision = submit_source;
    return submit_override;
}
int main(void) {
    option = "auto"; assert(configure() == -1 && !strcmp(decision, "default"));
    option = NULL; assert(configure() == -1 && !strcmp(decision, "default"));
    option = "0"; assert(configure() == 0 && !strcmp(decision, "launcher option=0"));
    option = "false"; assert(configure() == 0 && !strcmp(decision, "launcher option=0"));
    option = "1"; assert(configure() == 1 && !strcmp(decision, "launcher option=1"));
    option = "true"; assert(configure() == 1 && !strcmp(decision, "launcher option=1"));
    /* Environment beats the launcher option. */
    environment = "0"; assert(configure() == 0 && !strcmp(decision, "env=0"));
    option = "0"; environment = "1"; assert(configure() == 1 && !strcmp(decision, "env=1"));
    /* Markers beat the environment and the option; inline-submit wins. */
    force_on = 1; assert(configure() == 1 && !strcmp(decision, "marker"));
    force_off = 1; assert(configure() == 0 && !strcmp(decision, "marker"));
    environment = "1"; option = "1"; assert(configure() == 0 && !strcmp(decision, "marker"));
    force_on = 0; assert(configure() == 0 && !strcmp(decision, "marker"));
    return 0;
}
'''.replace('    /* CONFIGURE */', block)
        compile_probe('gles-submit-option', harness, {})
        # Legacy builds read the launcher option too since 2026-11-29.
        legacy = harness
        compile_probe('gles-submit-option-legacy', legacy, {}, extra_flags=('/DHOMM5_LEGACY_UI',))

    def test_all_driver_calls_have_a_proxy(self):
        source=(ROOT/'android/render/h5r_gles.c').read_text(encoding='utf8')
        proxies=(ROOT/'android/render/h5r_gles_submit.h').read_text(encoding='utf8')
        # This callback is explicitly queued on the owner, before the GL aliases.
        # Its placement and asynchronous dispatch are covered by test_gles_msaa_passes.
        from test_d3d_lifecycle import function
        source=source.replace(function(source, 'static void gl_pass_samples_run('), '')
        # The black-frame guard's late sample runs on the owner as well, above the aliases (test_gl_black_guard).
        late='static void gl_black_probe_run('
        self.assertLess(source.index(late), source.index('#include "h5r_gles_submit.h"'))
        source=source.replace(function(source, late), '')
        calls=set(re.findall(r'\b((?:gl|egl)[A-Z]\w*)\s*\(',source))
        wrapped=set(re.findall(r'^#define ((?:gl|egl)[A-Z]\w*) h5q_',proxies,re.M))
        self.assertTrue(calls)
        self.assertFalse(calls-wrapped,'Unproxied driver calls: '+str(calls-wrapped))
        self.assertFalse(re.findall(r'G\.(?:buffer_storage|fb_tex_ms|rb_ms)\s*\(',source))
if __name__=='__main__':unittest.main()
