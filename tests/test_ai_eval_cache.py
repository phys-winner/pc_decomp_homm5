"""Exercise production AI memo admission and lifted fallback without guest inputs."""
import sys
import unittest

from test_static_tls import ROOT, compile_probe

sys.path.insert(0, str(ROOT / "tools"))
from android_tools import TOOLCHAIN


HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
typedef int pid_t;
typedef void (*void_fn)(void);
static unsigned char memory[0xc00000];
#define ADDR(a) (memory + (uint32_t)(a))
#define MEM32(a) (*(uint32_t *)ADDR(a))
#define F_OK 0
#define CLOCK_MONOTONIC 1
static uint32_t g_eax, g_ecx, g_edx, g_esp;
static int on, off, check, hooks, originals, scores, effect_installs;
static int gettid(void) { return 1; }
static int clock_gettime(int id, struct timespec *t) { (void)id; t->tv_sec=0; t->tv_nsec=0; return 0; }
static const char *void_data_dir(void) { return "userdata"; }
static char last_log[256];
static void void_log(const char *format, ...) { snprintf(last_log, sizeof last_log, "%s", format); }
#ifdef HOMM5_LEGACY_UI
static int void_vm_readable(uint32_t a, uint32_t n) { return (uint64_t)a+n <= sizeof memory; }
#endif
static int access(const char *path, int flags) {
    (void)flags;
    if (!strcmp(path, "userdata/ai_cache_on")) return !on;
    if (!strcmp(path, "userdata/ai_cache_off")) return !off;
    assert(!strcmp(path, "userdata/ai_cache_check")); return !check;
}
static void ability_original(void) { ++originals; g_eax=1; g_ecx=2; g_edx=3; g_esp+=8; }
static void_fn ability_hook;
static void_fn void_dispatch_find(uint32_t a) { (void)a; return ability_original; }
static void void_dispatch_add(uint32_t a, void_fn fn) { (void)a; ability_hook=fn; ++hooks; }
/*SOURCE*/
#ifndef HOMM5_LEGACY_UI
static void effect_install(void) { ++effect_installs; }
#endif
void sub_00BFC2A0_lifted(void) {
    ++scores;
    uint32_t esp=g_esp;
    for (int i=0; i<2; ++i) {
        g_ecx=0x2000; g_esp=esp-0x100;
        MEM32(g_esp)=0x777777; MEM32(g_esp+4)=52;
        (ability_hook ? ability_hook : ability_original)();
        assert(g_eax==1 && g_ecx==2 && g_edx==3 && g_esp==esp-0x100+8);
    }
    g_esp=esp+16;
}
static void run(int enabled, int disabled, int checking, int signature, int expected) {
    mode=0; eval_depth=0; on=enabled; off=disabled; check=checking;
    hooks=originals=scores=effect_installs=0; ability_hook=NULL;
    memset(&stats, 0, sizeof stats); memset(last_log, 0, sizeof last_log);
    memcpy(ADDR(0x00BFC2A0), "\x83\xec\x0c\x53\x33\xdb\x55\x56", 8);
    memcpy(ADDR(HAS_ABILITY_THUNK), "\x2b\x49\xfc\xe9", 4);
    MEM32(HAS_ABILITY_THUNK+4)=0x008A34C0u-HAS_ABILITY_THUNK-8u;
    if (!signature) memory[HAS_ABILITY_THUNK]^=1;
    g_esp=0x10000; sub_00BFC2A0();
    assert(mode==expected && scores==1 && g_esp==0x10010 && !eval_depth);
    assert(hooks==(expected>0) && originals==(expected==1 ? 1 : 2));
    if (expected<0) assert(!stats.evals && !stats.calls && !stats.hits);
    else assert(stats.evals==1 && stats.calls==2 && stats.hits==1);
#ifdef HOMM5_LEGACY_UI
    assert(!effect_installs);
#else
    assert(effect_installs==1);
#endif
}
int main(void) {
#ifndef HOMM5_LEGACY_UI
    run(0,0,0,1,1); run(0,0,1,1,2);
    run(1,0,0,1,1); run(0,1,1,1,-1);
#else
    run(0,0,0,1,-1); run(0,0,1,1,-1);
    assert(!strcmp(last_log, "[ai-cache] off: legacy evaluation window unverified"));
#ifdef TEST_VANILLA
    run(1,0,0,1,1); run(1,0,1,1,2); run(1,1,1,1,-1);
    run(1,0,0,0,-1);
    assert(!strcmp(last_log, "[ai-cache] legacy signature mismatch; lifted fallback"));
#else
    run(1,0,0,1,-1); run(1,0,1,1,-1);
#endif
#endif
    puts("PASS AI memo admission: edition defaults, opt-in, off/check precedence, signatures, lifted side effects");
}
'''


class AiEvalCacheTest(unittest.TestCase):
    def test_edition_admission_and_lifted_fallback(self):
        text = (ROOT / "android/host/ai_eval_cache.c").read_text()
        # Use the real score/HasAbility path; unrelated ToE text/effect kernels follow it.
        source = text[:text.index('\n#ifndef HOMM5_LEGACY_UI\n/* Text lookup')]
        source = source.replace('#include "host.h"', '').replace('#include <unistd.h>', '')
        for edition in ("toe", "vanilla", "hof", "unspecified-legacy"):
            with self.subTest(edition=edition):
                defines = ""
                if edition != "toe":
                    defines += "#define HOMM5_LEGACY_UI\n"
                if edition in ("vanilla", "hof"):
                    defines += f'#define HOMM5_EDITION "{edition}"\n'
                if edition == "vanilla":
                    defines += "#define TEST_VANILLA\n"
                compile_probe("ai_eval_admission_" + edition,
                              defines + HARNESS.replace("/*SOURCE*/", source), {},
                              compiler_override=TOOLCHAIN / "bin/clang-cl.exe",
                              extra_flags=("/clang:-Wno-unused-variable",))


if __name__ == "__main__":
    unittest.main()
