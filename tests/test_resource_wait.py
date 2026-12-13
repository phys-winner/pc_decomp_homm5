"""Scope Sleep(0) handoff to the unchanged resource command loop."""
import unittest
import subprocess
from test_static_tls import ROOT,compile_probe
from test_adler_native import TOOLCHAIN

HARNESS=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <errno.h>
static uint8_t memory[0x1200000];
#define MEM32(p) (*(uint32_t*)(memory+(uint32_t)(p)))
typedef void (*void_fn)(void);
static uint32_t g_esp=0x1000,g_eax,g_ecx=17,g_edx=29;
static int owned=1,begins,ends,sleeps,yields,short_sleeps,long_sleeps,previous,lookups,frees,nest,interrupt_once;
static int void_verbose;
static void void_log(const char *text,...) {(void)text;}
static uint32_t saved_esp,saved_eax,saved_ecx,saved_edx;
static void void_blocking_begin(void) {
    assert(owned);owned=0;++begins;
    saved_esp=g_esp;saved_eax=g_eax;saved_ecx=g_ecx;saved_edx=g_edx;
    g_esp=0xBAD00000;g_eax=0xABCDEF12;g_ecx=0xDEADBEEF;g_edx=0x1234;
}
static void void_blocking_end(void) {
    assert(!owned);owned=1;++ends;
    g_esp=saved_esp;g_eax=saved_eax;g_ecx=saved_ecx;g_edx=saved_edx;
}
static int test_nanosleep(const struct timespec *delay,struct timespec *remaining) {
    assert(!owned && delay->tv_sec==0 && delay->tv_nsec<=250000 && delay->tv_nsec>0);++sleeps;
    if(delay->tv_nsec==50000)++short_sleeps;
    if(delay->tv_nsec==250000)++long_sleeps;
    if(interrupt_once){interrupt_once=0;remaining->tv_sec=0;remaining->tv_nsec=100000;errno=EINTR;return -1;}
    return 0;
}
#define nanosleep test_nanosleep
static int test_sched_yield(void){assert(!owned);++yields;return 0;}
#define sched_yield test_sched_yield
static void prior_sleep(void) {assert(owned);++previous;g_eax=0;g_esp+=8;}
static void_fn sleep_thunk=prior_sleep;
static uint32_t void_module_handle(const char *name) {assert(!strcmp(name,"kernel32.dll"));return 1;}
static uint32_t void_gstrdup(const char *name) {assert(!strcmp(name,"Sleep"));++lookups;return 2;}
static uint32_t void_module_proc(uint32_t module,uint32_t name) {assert(module==1&&name==2);return 3;}
static void void_gfree(uint32_t name) {assert(name==2);++frees;}
static void_fn void_dispatch_find(uint32_t thunk) {assert(thunk==3);return sleep_thunk;}
static void void_dispatch_add(uint32_t thunk,void_fn fn) {assert(thunk==3);sleep_thunk=fn;}
static void_fn void_resolve(uint32_t thunk){assert(thunk==3);return sleep_thunk;}
static void original_loader(void);
#define sub_00B73DB0 original_loader
#define sub_009354B0 original_loader
#define sub_00480D40 original_loader
#define sub_00C68F50 original_loader
#define sub_008C5FF0 original_loader
#define sub_00A468D0 original_loader
#include "actual.h"
static uint32_t poll_return=RESOURCE_POLL_RETURN;
static void invoke_sleep_at(uint32_t ms,uint32_t ret) {
    uint32_t e=g_esp,ecx=g_ecx,edx=g_edx;
    MEM32(e)=ret;MEM32(e+4)=ms;
    if(ret==RESOURCE_POLL_RETURN){MEM32(e)=0xDEAD0000;void_resource_poll_sleep();assert(MEM32(e)==0xDEAD0000);}
    else if(ret==GEOMETRY_POLL_RETURN){MEM32(e)=0xDEAD0000;void_resource_geometry_poll_sleep();assert(MEM32(e)==0xDEAD0000);}
    else sleep_thunk();
    assert(g_esp==e+8 && !g_eax && g_ecx==ecx && g_edx==edx && owned);
    g_esp=e;
}
static void original_loader(void) {
    if(nest){nest=0;unsigned polls=resource_wait_polls;void_resource_wait_dispatch();assert(resource_wait_depth==1&&resource_wait_polls==polls);}
    int was=begins;
    int old_sleeps=sleeps,old_yields=yields;
    /* Nested useful callbacks never acquire a timed delay or a new handoff. */
    invoke_sleep_at(0,0x0066B4B8u);invoke_sleep_at(0,0x0066D878u);invoke_sleep_at(0,0x006B13C6u);
    invoke_sleep_at(0,0xDEAD0000u); /* actual unmodified generated callback frame */
    invoke_sleep_at(17,poll_return);
    assert(begins==was&&sleeps==old_sleeps&&yields==old_yields);
    for(unsigned i=0;i<34;++i)invoke_sleep_at(0,poll_return);
    assert(begins==was+34&&yields==old_yields+8);
    g_esp+=4;
}
int main(void) {
    MEM32(RESOURCE_SLEEP_IAT)=3;
    void_resource_wait_dispatch();assert(g_esp==0x1004 && !resource_wait_depth && lookups==1&&frees==1);
    assert(begins==34&&ends==34&&sleeps==26&&previous==5&&short_sleeps==24&&long_sleeps==2);
    invoke_sleep_at(0,RESOURCE_POLL_RETURN);assert(previous==6&&begins==34); /* outside scope */
    nest=1;interrupt_once=1;void_resource_wait_dispatch();
    assert(!resource_wait_depth && begins==102&&ends==102&&sleeps==79&&previous==16&&yields==24);
    assert(lookups==1&&frees==1&&g_ecx==17&&g_edx==29&&owned);
    poll_return=GEOMETRY_POLL_RETURN;void_resource_geometry_wait();
    assert(!resource_wait_depth && begins==136&&ends==136&&sleeps==105&&previous==21&&yields==32);
    puts("PASS resource wait: exact poll return, nested callbacks unchanged, released yield/50us/250us backoff, scope reset, EINTR and stdcall state");
}
'''

class ResourceWaitTest(unittest.TestCase):
    def test_prepared_poll_calls(self):
        import sys
        sys.path.insert(0,str(ROOT/'tools'))
        import build_android as builder
        for edition,unit in (('toe','game_0582.c'),('vanilla','game_0424.c'),('hof','game_0044.c')):
            with self.subTest(edition=edition):
                builder.configure_edition(edition);builder.PGO_USE=True
                builder.OUT=ROOT/'build/tests/resource-wait-prepared'/edition
                root=ROOT/'generated'/(('game-x86') if edition=='toe' else edition+'/game-x86')
                prepared,_=builder.override_source(root/unit,True)
                self.assertIn('RECOMP_CALL_P(void_resource_poll_sleep,',prepared.read_text())
                unit={'toe':'game_0657.c','vanilla':'game_0392.c','hof':'game_0512.c'}[edition]
                prepared,_=builder.override_source(root/unit,True)
                text=prepared.read_text()
                self.assertIn('RECOMP_CALL_P(void_resource_geometry_poll_sleep,',text)
                self.assertIn('RECOMP_CALL_P(void_resource_geometry_wait_dispatch,',text)

    def test_generated_poll_sites(self):
        import sys
        sys.path.insert(0,str(ROOT/'tools'))
        import build_android as builder
        from test_d3d_lifecycle import function
        cases=(('toe','game_0582.c','00B73DB0','00B73E3F','00B73E45'),
               ('vanilla','game_0424.c','009354B0','0093553F','00935545'),
               ('hof','game_0044.c','00480D40','00480DCF','00480DD5'))
        for edition,unit,entry,site,ret in cases:
            with self.subTest(edition=edition):
                root=ROOT/'generated'/(('game-x86') if edition=='toe' else edition+'/game-x86')
                body=function((root/unit).read_text(),'void sub_'+entry+'(void) {').encode()
                self.assertEqual(int(ret,16)-int(site,16),6)
                routed=builder.resource_poll_seam(body,edition,module='game')
                self.assertEqual(routed.count(b'RECOMP_CALL(void_resource_poll_sleep)'),1)
                self.assertIn(b'0x'+ret.encode()+b':',body)
                self.assertEqual(builder.resource_poll_seam(body,edition,module='host'),body)
        cases=(('toe','game_0657.c','00C68F50','00C68FB2'),
               ('vanilla','game_0392.c','008C5FF0','008C6052'),
               ('hof','game_0512.c','00A468D0','00A46932'))
        for edition,unit,entry,ret in cases:
            with self.subTest(geometry=edition):
                root=ROOT/'generated'/(('game-x86') if edition=='toe' else edition+'/game-x86')
                body=function((root/unit).read_text(),'void sub_'+entry+'(void) {').encode()
                routed=builder.resource_poll_seam(body,edition,module='game')
                self.assertEqual(routed.count(b'RECOMP_CALL(void_resource_geometry_poll_sleep)'),1)
                self.assertIn(b'0x'+ret.encode()+b':',body)
                caller=b'RECOMP_CALL_P(sub_'+entry.encode()+b', 0x17u, 0x17u, 0, 7);'
                import native_routes
                routed,_,_=native_routes.apply_native_routes(caller,edition,module='game',groups=('resource_geometry_wait',))
                self.assertIn(b'RECOMP_CALL_P(void_resource_geometry_wait_dispatch,',routed)

    def test_native_one_bone_is_default_and_original_escape_is_cached(self):
        source=(ROOT/'android/host/zlib_resource_native.c').read_text()
        source=source[source.index('static int resource_original('):source.index('typedef float resource_f4')]
        harness=r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
static int native_calls,original_calls,logs;
static const char *void_data_dir(void) {return ".";}
static void void_log(const char *text,...) {(void)text;++logs;}
#include "native_mode.h"
static void original_skin(void) {++original_calls;}
void void_skin_math_one(void) {++native_calls;}
#define SKIN_ORIGINAL original_skin
#include "actual.h"
int main(int argc,char **argv) {
    int original=argc>1; (void)argv;
    remove("native-resource-original");
    if(original){FILE *f=fopen("native-resource-original","wb");assert(f);fputs("1",f);fclose(f);}
    void_resource_skin_one();assert(native_calls==!original && original_calls==original && logs==1);
    FILE *f=fopen("native-resource-original","wb");assert(f);fputs(original?"0":"1",f);fclose(f);
    void_resource_skin_one();assert(native_calls==2*!original && original_calls==2*original && logs==1);
    remove("native-resource-original");
    puts("PASS resource native default/original cached policy");
}
'''
        compile_probe('resource_native_policy',harness,{'actual.h':source},['/O2'],
                      compiler_override=TOOLCHAIN/'bin/clang-cl.exe')
        result=subprocess.run([str(ROOT/'build/tests/resource_native_policy/probe.exe'),'original'],
                              cwd=ROOT/'build/tests/resource_native_policy',capture_output=True,text=True)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr)

    def test_all_editions(self):
        source=(ROOT/'android/host/zlib_resource_native.c').read_text()
        source=source[:source.index('static int resource_original(')]
        source=source.replace('#include "host.h"','').replace('#include "native_mode.h"','')
        source=source.replace('#include <sched.h>','')
        for edition in range(3):
            with self.subTest(edition=edition):
                definitions=f'#define RESOURCE_EDITION {edition}\n'+('#define HOMM5_LEGACY_UI\n' if edition else '')
                compile_probe('resource_wait_'+str(edition),definitions+HARNESS,
                              {'actual.h':source},['/O2','/clang:-Wno-unused-variable'],
                              compiler_override=TOOLCHAIN/'bin/clang-cl.exe')

if __name__=='__main__':unittest.main()
