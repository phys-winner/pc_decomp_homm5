"""Differential execution of the unchanged lifted zlib1 Adler and native adapter."""
import re
import subprocess
import sys
import unittest
from test_static_tls import ROOT, compile_probe

sys.path.insert(0, str(ROOT / "tools"))
from android_tools import CLANG, TOOLCHAIN

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint8_t memory[1100000];
static uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esi, g_edi, g_ebp, g_esp;
static uint32_t g_flag_k, g_flag_a, g_flag_b, g_flag_cf;
#define eax g_eax
#define ecx g_ecx
#define edx g_edx
#define ebx g_ebx
#define esi g_esi
#define edi g_edi
#define ebp g_ebp
#define esp g_esp
#define GPTR(a) (memory + (uint32_t)(a))
#define ADDR(a) ((uintptr_t)GPTR(a))
#define MEM8(a) (*GPTR(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define PUSH32(s,v) ((s)-=4, MEM32(s)=(v))
#define POP32_VAL(s) ((s)+=4, MEM32((s)-4))
#define RECOMP_REGS_LOCALS
#define RECOMP_REGS_OUT() ((void)0)
#define RECOMP_ENTER(a) ((void)0)
#define RECOMP_BACKEDGE() ((void)0)
#define RECOMP_FLAGS_OUT() (g_flag_k=_flag_k,g_flag_a=_flag_a,g_flag_b=_flag_b,g_flag_cf=_cf)
enum { FK_NONE, FK_EFLAGS, FK_TEST, FK_CMP, FK_ADD, FK_INC, FK_DEC };
#define CMP_B(a,b) ((uint32_t)(a)<(uint32_t)(b))
#define CMP_AE(a,b) ((uint32_t)(a)>=(uint32_t)(b))
#define CMP_NE(a,b) ((a)!=(b))
#define TEST_NZ(a,b) (((a)&(b))!=0)
#define TEST_Z(a,b) (((a)&(b))==0)
static uint32_t recomp_flags_pack(uint32_t r, uint32_t c, int o, int a)
{ (void)r; (void)c; (void)o; (void)a; return 0; }
static int void_vm_readable(uint32_t p, uint32_t n)
{ return p >= 0x100 && (uint64_t)p+n <= sizeof memory; }
static void (*original_adler)(void);
#include <math.h>
#include <string.h>
double g_st[8];
int64_t g_st_i64[8];
int g_fp_top, void_fpu_cmp;
uint16_t g_fpu_cw, g_fpu_sw, g_fpu_tw = 0xffff;
unsigned g_fpu_top_bias;
void void_lift_trap(uint32_t address, const char *instruction) { fprintf(stderr, "LIFT TRAP %08X %s\n", address, instruction ? instruction : ""); exit(3); }
int void_lift32_span(uintptr_t memory, unsigned bytes, unsigned write, uint32_t pc) { (void)memory; (void)bytes; (void)write; (void)pc; return 1; }
static inline double fp_ld80(const uint8_t *p) { (void)p; return 0; }
static inline void fp_st80(uint8_t *p, double v) { (void)p; (void)v; }
#include "instruction_math.h"
#include "lifted.h"
#include "kernel.h"
#include "adapter.h"
static unsigned fallbacks;
static void fallback(void) { ++fallbacks; sub_15001000(); }
static void reset(uint32_t seed, uint32_t buffer, uint32_t length) {
    g_esp=0x1000; g_eax=0x1234; g_ecx=0x5678; g_edx=0xABCD;
    g_ebx=0x12345678; g_esi=0x23456789; g_edi=0x34567890; g_ebp=0x456789AB;
    g_flag_k=FK_NONE; g_flag_a=17; g_flag_b=39; g_flag_cf=1;
    MEM32(g_esp)=0xDEADBEEF; MEM32(g_esp+4)=seed;
    MEM32(g_esp+8)=buffer; MEM32(g_esp+12)=length;
}
static void compare(uint32_t seed, uint32_t buffer, uint32_t length) {
    reset(seed,buffer,length); sub_15001000();
    uint32_t result=g_eax, kind=g_flag_k, a=g_flag_a, b=g_flag_b, cf=g_flag_cf;
    uint32_t expected_ecx=g_ecx,expected_edx=g_edx;
    reset(seed,buffer,length); native_adler();
    assert(g_eax==result && g_esp==0x1004);
    assert(g_ecx==expected_ecx && g_edx==expected_edx);
    assert(g_ebx==0x12345678 && g_esi==0x23456789 && g_edi==0x34567890 && g_ebp==0x456789AB);
    assert(g_flag_k==kind && g_flag_a==a && g_flag_b==b && g_flag_cf==cf);
    assert(MEM32(0x1000)==0xDEADBEEF && MEM32(0x1004)==seed);
}
int main(void) {
    const uint32_t lengths[]={0,1,2,15,16,17,31,32,127,128,129,255,4095,4096,4097,
        5551,5552,5553,11104,11105,14400,31329,129600,131071,131072,131073,1048576};
    const uint32_t seeds[]={0,1,0xFFFFFFFF,0xFFF0FFF0,0xFFF1FFF1,0xFFFF0000,0x0000FFFF,0x12345678};
    uint32_t rng=0xAB123CD;
    original_adler=fallback;
    for(unsigned pattern=0;pattern<3;++pattern) {
        for(unsigned j=0;j<sizeof memory;++j) { rng=rng*1664525u+1013904223u;
            memory[j]=pattern==0?0:pattern==1?255:(uint8_t)(rng>>24); }
        for(unsigned s=0;s<sizeof seeds/sizeof *seeds;++s)
            for(unsigned n=0;n<sizeof lengths/sizeof *lengths;++n) {
                compare(seeds[s],0x2001,lengths[n]);
                compare(seeds[s],0,lengths[n]);
            }
        for(unsigned i=0;i<200;++i) {
            rng=rng*1664525u+1013904223u; uint32_t seed=rng;
            rng=rng*1664525u+1013904223u;
            compare(seed,0x2000+(i&15u),rng%16000u);
        }
    }
    assert(fallbacks==24); /* NULL/len1 preserves the original read, never native NULL deref. */
    /* Each update is observable; verify tiny byte writer updates as a chain. */
    uint32_t lifted=1,native=1;
    for(unsigned i=0;i<20000;++i) {
        reset(lifted,0x2000+i,1); sub_15001000(); lifted=g_eax;
        reset(native,0x2000+i,1); native_adler(); native=g_eax; assert(lifted==native);
    }
    /* Terrain first hashes its 11-byte header. Verify canonicalization and
     * the live header seed against the full lifted NMAX path. Include a==0. */
    const uint32_t canonical[]={0,1,65520,0xFFF0FFF0,0xFFF00000,0x0000FFF0};
    for(unsigned s=0;s<sizeof seeds/sizeof *seeds;++s) {
        uint32_t header=h5z_adler_tiny(seeds[s],GPTR(0x3000),11);
        assert((header&65535u)<65521u && (header>>16)<65521u);
        for(unsigned n=0;n<sizeof lengths/sizeof *lengths;++n) {
            uint32_t len=lengths[n];compare(header,0x2001,len);
            for(unsigned c=0;c<sizeof canonical/sizeof *canonical;++c) {
                compare(canonical[c],0x2001,len);
            }
        }
    }
    /* Reuse the exact address/length, change the last byte, and keep every
     * resulting checksum and register/flag result tied to live contents. */
    for(unsigned i=0;i<32;++i) {
        memory[0x2001+31329-1]^=(uint8_t)(i+1);
        compare(i*1234567u,0x2001,31329);
    }
    puts("PASS Adler: lifted differential, unusual/canonical live seeds, observed lengths, last-byte mutations, NMAX, NULL, ABI and flags");
    return 0;
}
'''

# Execute the vector branch on the host as well: literal lane semantics for
# just the widening operations used here. The separate ARM object test checks
# that the real NDK intrinsics emit NEON, rather than linking this test shim.
NEON_LANES = r'''
typedef struct { uint8_t v[16]; } uint8x16_t;
typedef struct { uint8_t v[8]; } uint8x8_t;
typedef struct { uint16_t v[8]; } uint16x8_t;
typedef struct { uint32_t v[4]; } uint32x4_t;
static uint32x4_t vdupq_n_u32(uint32_t n){uint32x4_t r;for(unsigned i=0;i<4;++i)r.v[i]=n;return r;}
static uint32x4_t vaddq_u32(uint32x4_t a,uint32x4_t b){for(unsigned i=0;i<4;++i)a.v[i]+=b.v[i];return a;}
static uint16x8_t vpaddlq_u8(uint8x16_t a){uint16x8_t r;for(unsigned i=0;i<8;++i)r.v[i]=(uint16_t)a.v[2*i]+a.v[2*i+1];return r;}
static uint32x4_t vpadalq_u16(uint32x4_t a,uint16x8_t b){for(unsigned i=0;i<4;++i)a.v[i]+=(uint32_t)b.v[2*i]+b.v[2*i+1];return a;}
static uint32_t vaddvq_u32(uint32x4_t a){return a.v[0]+a.v[1]+a.v[2]+a.v[3];}
static uint8x16_t vld1q_u8(const uint8_t *p) { uint8x16_t r; memcpy(r.v,p,16);return r; }
static uint8x8_t vget_low_u8(uint8x16_t a) { uint8x8_t r;memcpy(r.v,a.v,8);return r; }
static uint8x8_t vget_high_u8(uint8x16_t a) { uint8x8_t r;memcpy(r.v,a.v+8,8);return r; }
static uint16x8_t vmull_u8(uint8x8_t a,uint8x8_t b) {
    uint16x8_t r;for(unsigned i=0;i<8;++i)r.v[i]=(uint16_t)(a.v[i]*b.v[i]);return r;
}
static uint16x8_t vaddq_u16(uint16x8_t a,uint16x8_t b) {
    for(unsigned i=0;i<8;++i)a.v[i]=(uint16_t)(a.v[i]+b.v[i]);return a;
}
static uint32_t vaddlvq_u16(uint16x8_t a) { uint32_t r=0;for(unsigned i=0;i<8;++i)r+=a.v[i];return r; }
static uint32_t vaddlvq_u8(uint8x16_t a) { uint32_t r=0;for(unsigned i=0;i<16;++i)r+=a.v[i];return r; }
'''


class AdlerNativeTest(unittest.TestCase):
    def run_differential(self, vector=False):
        lifted = (ROOT / "generated/zlib1-x86/zlib1_0000.c").read_text()
        lifted = lifted[lifted.index("void sub_15001000"):lifted.index("void sub_15001250")]
        native = (ROOT / "android/host/zlib_native.c").read_text()
        adapter = native[native.index("static void native_adler("):native.index("static back_stream *back_find")]
        compile_probe("adler_vector_lanes" if vector else "adler_native", HARNESS, {
            "lifted.h": lifted,
            "kernel.h": (ROOT / "android/host/zlib_adler_native.c").read_text(),
            "adapter.h": adapter,
            "arm_neon.h": NEON_LANES,
        }, ["/O2", "/wd4101", "/wd4102", "/wd4189", "/wd4702",
            "/clang:-Wno-unused-variable", "/clang:-Wno-unused-label",
            *(["/D__aarch64__", "/I."] if vector else [])],
            compiler_override=TOOLCHAIN / "bin/clang-cl.exe")

    def test_lifted_differential_and_abi(self):
        self.run_differential()

    def test_vector_lane_differential(self):
        self.run_differential(vector=True)

    def test_arm64_neon_object(self):
        out = ROOT / "build/tests/adler_native"
        out.mkdir(parents=True, exist_ok=True)
        obj = out / "adler-arm64.o"
        result = subprocess.run([str(CLANG), "--target=aarch64-linux-android26", "-O2", "-c",
                                 str(ROOT / "android/host/zlib_adler_native.c"), "-o", str(obj)],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        dis = subprocess.check_output([str(TOOLCHAIN / "bin/llvm-objdump.exe"), "-d", str(obj)], text=True)
        self.assertRegex(dis, r"\bumull\b")
        self.assertRegex(dis, r"\buaddlv\b")

    def test_dispatch_route_keeps_pgo_body_unchanged(self):
        native = (ROOT / "android/host/zlib_native.c").read_text()
        self.assertIn("void_dispatch_add(0x15001000u, native_adler)", native)
        builder = (ROOT / "tools/build_android.py").read_text()
        self.assertNotIn('"sub_15001000"', builder)
        common = (ROOT / "tools/common_lib.py").read_text()
        self.assertIn('"zlib1"', common)
        for edition in ("", "vanilla/", "hof/"):
            root = ROOT / "generated" / edition
            original = (root / "zlib1-x86/zlib1_0000.c").read_text()
            self.assertEqual(original[:original.index("void sub_15001250")],
                             (ROOT / "generated/zlib1-x86/zlib1_0000.c").read_text().split("void sub_15001250")[0])
            self.assertIn("{0x15001000u, sub_15001000}", (root / "zlib1-x86/recomp_dispatch.c").read_text())
            # World writers call the imported pointer, not a bypassing direct call.
            for path in (root / "game-x86").glob("game_*.c"):
                self.assertNotRegex(path.read_text(), r"RECOMP_CALL(?:_P)?\(sub_15001000\b")


if __name__ == "__main__":
    unittest.main()
