"""Product comparisons and balanced live stack values; inactive slots are private."""
import sys,unittest
from test_static_tls import ROOT,compile_probe
from test_mmx_packed import pc_header
from test_fmod_stream import COMPILER
sys.path.insert(0,str(ROOT/'tools'))
import x87_locals

class LeanX87Test(unittest.TestCase):
    def test_live_values_shadows_recentres_and_compare_masks(self):
        core=(ROOT/'android/host/core.c').read_text()
        definitions=core[core.index('VOID_HIDDEN uint32_t g_eax'):core.index('#define VOID_ENTER_RING')]
        source=r'''
#include <assert.h>
#include <stdio.h>
#include "recomp_types.h"
/* DEFINITIONS */
static uint64_t rng=0x9e3779b97f4a7c15ull;
static uint64_t random64(void){rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;return rng;}
int main(void) {
    double values[8];int64_t shadows[8];unsigned depth=0,recentres=0;
    for(unsigned n=0;n<100000;n++) {
        if(n%31==0) {
            double v[8];int64_t s[8];memcpy(v,g_st,64);memcpy(s,g_st_i64,64);
            g_fp_sp=n%2?8:RECOMP_X87_SLOTS-9;
            memcpy(g_st,v,64);memcpy(g_st_i64,s,64);++recentres;
        }
        if(!depth || (depth<8 && (random64()&1))) {
            uint64_t bits=random64();double v;memcpy(&v,&bits,8);
            for(unsigned k=depth;k;k--){values[k]=values[k-1];shadows[k]=shadows[k-1];}
            values[0]=v;shadows[0]=(int64_t)random64();fp_push(v);g_st_i64[0]=shadows[0];++depth;
        } else {
            double v=fp_pop();assert(!memcmp(&v,values,8));--depth;
            memmove(values,values+1,depth*8);memmove(shadows,shadows+1,depth*8);
        }
        assert(g_fp_top==(int)depth);assert(!memcmp(values,g_st,depth*8));assert(!memcmp(shadows,g_st_i64,depth*8));
        /* Deliberately poison inactive payloads: the next balanced push replaces them. */
        for(unsigned k=depth;k<8;k++){uint64_t q=random64();memcpy(&g_st[k],&q,8);g_st_i64[k]=(int64_t)random64();}
    }
    const uint64_t edges[]={0,0x8000000000000000ull,0x7ff0000000000000ull,0xfff0000000000000ull,
        0x7ff8000000000000ull,0xfff123456789abcdull,1,0x8000000000000001ull,0x7fefffffffffffffull};
    const unsigned masks[]={1,5,0x40,0x41,0x44};
    for(unsigned n=0;n<20000;n++) {
        uint64_t a=n<81?edges[n/9]:random64(),b=n<81?edges[n%9]:random64();double x,y;memcpy(&x,&a,8);memcpy(&y,&b,8);
        int expected=x<y?-1:x>y?1:x==y?0:2;
        assert(FPU_CMP(x,y)==expected);void_fpu_cmp=expected;
        g_fp_top=n%9;g_fpu_sw=(uint16_t)random64();g_fpu_top_bias=n&7;
        for(unsigned k=0;k<5;k++) {
            unsigned test=(lift32_status()>>8)&masks[k];
            assert(lift32_cmp_test(x,y,masks[k])==!!test);
            assert(lift32_cmp_parity(x,y,masks[k])==recomp_parity8((uint8_t)test));
        }
    }
    assert(recentres>1000);puts("PASS lean: 100000 balanced live-stack/shadow operations; poisoned inactive cells; 100000 compare-mask cases, unordered and signed zero");
}
'''.replace('/* DEFINITIONS */',definitions)
        compile_probe('x87_lean_live',source,{'recomp_types.h':pc_header((ROOT/'android/runtime/recomp_types.h').read_text()),'instruction_math.h':(ROOT/'android/runtime/instruction_math.h').read_text()},extra_flags=('/O2','/DRECOMP_X87_LEAN','/DRECOMP_X87_WINDOW'),compiler_override=COMPILER)

    def test_jump_into_status_does_not_capture_wrong_operands(self):
        block=b'''void sub_00400000(void) {
    RECOMP_REGS_LOCALS
    goto L_00400004;
L_00400000:
    _fpu_cmp = FPU_CMP(a,b); /* 0x00400000: fcom st(1) */
L_00400004:
    SET_LO16(eax,lift32_status()); /* 0x00400004: fnstsw ax */
    x=HI8(eax); /* 0x00400006: test ah, 5 */
    if (!RECOMP_PF(x,0)) goto L_00400000; /* 0x00400008: jnp 0x400000 */
}
'''
        self.assertEqual(x87_locals.fold_status_branches(block),block)

    def test_environment_reset_invalidates_compare(self):
        block=b'''void sub_00400000(void) {
    RECOMP_REGS_LOCALS
    _fpu_cmp = FPU_CMP(a,b); /* 0x00400000: fcom st(1) */
    lift32_fninit(); /* 0x00400002: fninit */
    SET_LO16(eax,lift32_status()); /* 0x00400004: fnstsw ax */
    x=HI8(eax); /* 0x00400006: test ah, 5 */
    if (!RECOMP_PF(x,0)) goto L_00400000; /* 0x00400008: jnp 0x400000 */
}
'''
        self.assertEqual(x87_locals.fold_status_branches(block),block)
