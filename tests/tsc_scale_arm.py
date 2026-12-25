"""Exact ARM64 TSC scaling against the previous 128-bit expression, PC only."""
import subprocess
from pathlib import Path
import x87_lean_fist_arm as oracle
SOURCE = '\n#include "recomp_types.h"\nuint64_t failure[8],checks;\nstatic int one(uint64_t t,uint64_t f) {\n uint64_t expected=f?(uint64_t)(((unsigned __int128)t*3400000000u)/f):t;\n uint64_t got=recomp_tsc_scale(t,f);++checks;\n if(expected!=got){failure[0]=t;failure[1]=f;failure[3]=expected;failure[4]=got;return 1;}return 0;\n}\nint run(void) {\n const uint64_t ts[]={0,1,2,0xffffffffu,0x100000000ull,0x7fffffffffffffffull,0x8000000000000000ull,0xfffffffffffffffeull,UINT64_MAX};\n const uint64_t fs[]={0,1,2,3,24000000,26000000,1000000000,3400000000u,0xfffffffeu,0xffffffffu,0x100000000ull,0x100000001ull,0x8000000000000000ull,UINT64_MAX};\n for(unsigned i=0;i<sizeof(ts)/8;i++)for(unsigned j=0;j<sizeof(fs)/8;j++)if(one(ts[i],fs[j]))return 1;\n uint64_t rng=0x9e3779b97f4a7c15ull;\n for(unsigned i=0;i<200000;i++){rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;uint64_t t=rng;rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;if(one(t,i%5?(uint32_t)rng:rng))return 1;}\n return 0;\n}\n'
def main():
    runtime=subprocess.check_output([str(oracle.CLANG),'--target=aarch64-linux-android26','--rtlib=compiler-rt','-print-libgcc-file-name'],text=True).strip()
    code=Path(oracle.__file__).read_text().replace("out=ROOT/'build/tests/x87-lean-fist-arm'","out=ROOT/'build/tests/tsc-scale-arm'")
    code=code.replace("'-Wl,--no-undefined',str(out/'probe.c')","'-Wl,--no-undefined',str(out/'probe.c'),"+repr(runtime))
    scope=dict(__file__=oracle.__file__,__name__='tsc_scale_oracle')
    exec(compile(code,'tsc-scale-oracle','exec'),scope);scope['SOURCE']=SOURCE;scope['main']()
if __name__=='__main__':main()
