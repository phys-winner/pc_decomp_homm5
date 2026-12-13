"""Packed affine transform fast path versus each original SSE loop."""
import re
import sys
import unittest
from test_static_tls import ROOT, compile_probe
from test_mmx_packed import pc_header
from test_terrain_crc_native import body
from test_adler_native import TOOLCHAIN
sys.path.insert(0,str(ROOT/'tools'))
from build_android import packed_sse

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint8_t memory[0x20000];
#define VOID_GUEST_BASE ((uintptr_t)memory)
#define RECOMP_GENERATED_CODE
#define RECOMP_PLAIN_MEMORY
#define RECOMP_X87_WINDOW
#include "runtime.h"
uint32_t g_eax,g_ecx,g_edx,g_ebx,g_esi,g_edi,g_ebp,g_esp;
uint32_t g_flag_k,g_flag_a,g_flag_b,g_flag_cf,g_backedges,g_cur_func;
uint64_t g_mm[8];xmm_t g_xmm[8];uint32_t g_mxcsr;
double g_st_win[RECOMP_X87_SLOTS];int64_t g_st_i64_win[RECOMP_X87_SLOTS];int g_fp_sp,g_fp_top,void_fpu_cmp;
uint16_t g_fpu_cw;uint64_t g_fp_round_mask,g_fp_store_mask;
void (*recomp_yield_hook)(void);
static unsigned helper_calls,fallbacks;
static uint32_t counter_start=12;
static unsigned yields;
static void record_yield(void);
static void scalar_stub(void) {++helper_calls;g_esp+=4;}
#include "oracle.h"
static void original_matrix(void) {++fallbacks;oracle_matrix();}
static int void_vm_readable(uint32_t p,uint32_t n) {return p>=0x100 && (uint64_t)p+n<=sizeof memory;}
static int void_vm_writable(uint32_t p,uint32_t n) {return void_vm_readable(p,n);}
static int original_mode;
static int resource_original(void) {return original_mode;}
#include "native.h"
typedef struct {uint32_t gp[13];xmm_t xmm[8];} result;
static result yielded;
static result snapshot(void) {
    result r;const uint32_t v[]={g_eax,g_ecx,g_edx,g_ebx,g_esi,g_edi,g_ebp,g_esp,g_flag_k,g_flag_a,g_flag_b,g_flag_cf,g_backedges};
    memcpy(r.gp,v,sizeof v);memcpy(r.xmm,g_xmm,sizeof g_xmm);return r;
}
static void record_yield(void) {++yields;yielded=snapshot();}
static uint32_t rng;
static uint32_t next(void) {rng=rng*1664525u+1013904223u;return rng;}
static void setup(unsigned seed,unsigned count,unsigned alias,int special) {
    rng=seed;
    for(unsigned i=0;i<sizeof memory/4;++i)((uint32_t*)memory)[i]=next();
    g_esp=0x1000;g_ecx=0x3000;g_edx=0x4000;g_eax=next();g_ebx=next();g_esi=next();g_edi=next();g_ebp=next();
    g_flag_k=FK_ADD;g_flag_a=67;g_flag_b=38;g_flag_cf=1;g_backedges=counter_start;yields=0;
    for(unsigned i=0;i<32;++i)((uint32_t*)g_xmm)[i]=next();
    MEM32(g_esp)=0xABCD1234;MEM32(g_esp+4)=alias?g_edx+alias*4:0x8000;MEM32(g_esp+8)=count;
    if(!special)for(unsigned i=0;i<16;++i)((float*)GPTR(0x3000))[i]=(float)(int32_t)next()/10000000.f;
    if(!special)for(unsigned i=0;i<3*count;++i)((float*)GPTR(0x4000))[i]=(float)(int32_t)next()/10000000.f;
}
static void compare(unsigned seed,unsigned count,unsigned alias,int special) {
    setup(seed,count,alias,special);oracle_matrix();result expected=snapshot();
    unsigned expected_yields=yields;result expected_hook=yielded;
    uint8_t live[0xA000];memcpy(live,GPTR(0x2000),sizeof live);uint32_t argument=MEM32(0x1008);
    setup(seed,count,alias,special);void_resource_matrix_dispatch();result actual=snapshot();
    assert(!memcmp(expected.gp,actual.gp,sizeof expected.gp));
    assert(!memcmp(expected.xmm,actual.xmm,sizeof expected.xmm));
    assert(yields==expected_yields);
    if(yields) {
        assert(!memcmp(expected_hook.gp,yielded.gp,sizeof yielded.gp));
        assert(!memcmp(expected_hook.xmm,yielded.xmm,sizeof yielded.xmm));
    }
    assert(!memcmp(live,GPTR(0x2000),sizeof live) && argument==MEM32(0x1008));
}
int main(void) {
    for(unsigned seed=1;seed<200;++seed)
        for(unsigned alias=0;alias<4;++alias)compare(seed,2+(seed%20)*2,alias,seed&1);
    assert(!fallbacks);
    compare(203,3,0,1);assert(fallbacks==1 && helper_calls==2);
    original_mode=1;compare(204,8,0,1);assert(fallbacks==2);
    original_mode=0;
    const uint32_t counters[]={65534,65535,65536,0xFFFFFFFEu,0xFFFFFFFFu};
    for(unsigned hook=0;hook<2;++hook) {
        recomp_yield_hook=hook?record_yield:NULL;
        for(unsigned b=0;b<sizeof counters/sizeof *counters;++b) {
            counter_start=counters[b];compare(205,8,0,1);
        }
    }
    puts("PASS resource matrix " EDITION ": all GPR/SSE/flags/backedges, exact memory, NaNs, overlapping pair output, odd/original fallback");
}
'''

class ResourceMatrixTest(unittest.TestCase):
    def run_edition(self, edition, entry, index):
        oracle=body(entry,edition)
        helper=re.findall(r'RECOMP_CALL\((sub_[0-9A-F]{8})\)',oracle)[0]
        oracle=oracle.replace(f'sub_{entry:08X}','oracle_matrix').replace(helper,'scalar_stub')
        oracle=packed_sse(oracle.encode()).decode()
        native=(ROOT/'android/host/zlib_resource_native.c').read_text()
        native=native[native.index('typedef float resource_f4'):]
        definitions=f'#define MATRIX_ENTRY 0x{entry:X}u\n#define MATRIX_ORIGINAL original_matrix\n#define EDITION "{edition}"\n'
        compile_probe('resource_matrix_'+edition,definitions+HARNESS,
                      {'oracle.h':oracle,'native.h':native,
                       'runtime.h':pc_header((ROOT/'android/runtime/recomp_types.h').read_text())},
                      ['/O2','/W0','/clang:-fno-strict-aliasing','/clang:-fwrapv','/clang:-ffp-contract=off'],
                      compiler_override=TOOLCHAIN/'bin/clang-cl.exe')
    def test_toe(self):self.run_edition('toe',0xC67E00,0)
    def test_vanilla(self):self.run_edition('vanilla',0x8C4EA0,1)
    def test_hof(self):self.run_edition('hof',0xA45780,2)

if __name__=='__main__':unittest.main()
