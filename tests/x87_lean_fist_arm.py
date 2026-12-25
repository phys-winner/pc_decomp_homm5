"""Run the product's lean FIST against its integer oracle in native ARM64 code."""
import hashlib, json, subprocess, sys
from pathlib import Path
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm64_const import UC_ARM64_REG_SP, UC_ARM64_REG_LR, UC_ARM64_REG_X0

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
from android_tools import CLANG

SOURCE=r'''
#include "recomp_types.h"
uint64_t failure[8], checks;
void *memcpy(void *dst,const void *src,size_t count) {
    volatile unsigned char *d=dst;const volatile unsigned char *s=src;
    for(size_t i=0;i<count;i++)d[i]=s[i];return dst;
}
static int one(uint64_t raw) {
    double v; memcpy(&v,&raw,8);
    for(unsigned rc=0;rc<4;rc++) for(unsigned width=16;width<=64;width*=2) {
        unsigned status;
        uint16_t cw=0x027f|(rc<<10);
        uint64_t expected=lift32_fist_detail(v,width,cw,0,&status);
        uint64_t got=lift32_fist(v,width,cw,0);
        ++checks;
        if(expected!=got) {
            failure[0]=raw;failure[1]=width;failure[2]=cw;
            failure[3]=expected;failure[4]=got;return 1;
        }
        expected=lift32_fist_detail(v,width,cw,1,&status);
        got=lift32_fist(v,width,cw,1);++checks;
        if(expected!=got) {failure[0]=raw;failure[1]=width;failure[2]=cw|0x10000;
            failure[3]=expected;failure[4]=got;return 2;}
    }
    return 0;
}
int run(void) {
    unsigned char src[32],dst[32];
    for(unsigned shift=0;shift<16;shift++) for(unsigned width=1;width<=8;width*=2) {
        for(unsigned k=0;k<32;k++){src[k]=(unsigned char)(k*19+shift);dst[k]=0xa5;}
        uint64_t expected=0;
        for(unsigned k=0;k<width;k++)expected|=(uint64_t)src[shift+k]<<(8*k);
        uint64_t got=lift32_read((uintptr_t)(src+shift),width);++checks;
        if(got!=expected){failure[0]=shift;failure[1]=width;failure[3]=expected;failure[4]=got;return 4;}
        lift32_write((uintptr_t)(dst+shift),got,width);
        for(unsigned k=0;k<32;k++){++checks;if(dst[k]!=(k>=shift&&k<shift+width?src[k]:0xa5))return 5;}
    }
    const uint64_t mant[]={0,1,2,UINT64_C(0x7ffffffffffff),UINT64_C(0x8000000000000),
        UINT64_C(0x8000000000001),UINT64_C(0xffffffffffffe),UINT64_C(0xfffffffffffff)};
    for(unsigned exp=0;exp<2048;exp++) for(unsigned sign=0;sign<2;sign++)
        for(unsigned m=0;m<sizeof(mant)/sizeof(*mant);m++) {
            int r=one(((uint64_t)sign<<63)|((uint64_t)exp<<52)|mant[m]);if(r)return r;
        }
    uint64_t rng=UINT64_C(0x1234567887654321);
    for(unsigned i=0;i<200000;i++) {
        rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;
        int r=one(rng);if(r)return r;
    }
    const int64_t shadows[]={INT64_MIN,INT64_MIN+1,INT64_MAX,INT64_MAX-1,
        INT64_C(9007199254740993),-INT64_C(9007199254740993),1,-1,0};
    for(unsigned i=0;i<sizeof(shadows)/sizeof(*shadows);i++) for(unsigned rc=0;rc<4;rc++) {
        int64_t s=shadows[i];uint64_t q=lift32_fist_st0((double)s,s,64,0x027f|(rc<<10),0);
        ++checks;if(q!=(uint64_t)s){failure[0]=s;failure[3]=s;failure[4]=q;return 3;}
    }
    return 0;
}
'''

def main():
    out=ROOT/'build/tests/x87-lean-fist-arm';out.mkdir(parents=True,exist_ok=True)
    (out/'probe.c').write_text(SOURCE)
    cmd=[str(CLANG),'--target=aarch64-linux-android26','-O2','-fPIC','-fno-strict-aliasing','-fwrapv','-ffp-contract=off','-fno-math-errno','-DRECOMP_X87_LEAN','-DRECOMP_X87_WINDOW',
         '-DRECOMP_PLAIN_MEMORY','-I'+str(ROOT/'android/runtime'),'-nostdlib','-shared','-Wl,--no-undefined',str(out/'probe.c'),'-o',str(out/'probe.so')]
    r=subprocess.run(cmd,capture_output=True,text=True)
    if r.returncode:raise AssertionError(r.stderr)
    uc=Uc(UC_ARCH_ARM64,UC_MODE_ARM);symbols={};mapped=set();base=0x1000000;stop=0x5000000
    with (out/'probe.so').open('rb') as f:
        elf=ELFFile(f)
        for seg in elf.iter_segments():
            if seg['p_type']!='PT_LOAD':continue
            start=base+seg['p_vaddr'];end=start+seg['p_memsz']
            for page in range(start&~4095,(end+4095)&~4095,4096):
                if page not in mapped:uc.mem_map(page,4096);mapped.add(page)
            uc.mem_write(start,seg.data())
        for s in elf.get_section_by_name('.symtab').iter_symbols():
            if s['st_shndx']!='SHN_UNDEF':symbols[s.name]=base+s['st_value']
        for sec in elf.iter_sections():
            if sec['sh_type']!='SHT_RELA':continue
            import struct
            for rel in sec.iter_relocations():
                if rel['r_info_type']==1027:val=base+rel['r_addend']
                elif rel['r_info_type'] in (1025,1026):
                    sym=elf.get_section(sec['sh_link']).get_symbol(rel['r_info_sym']);val=symbols[sym.name]+rel['r_addend']
                else:raise AssertionError(('relocation',rel['r_info_type']))
                uc.mem_write(base+rel['r_offset'],struct.pack('<Q',val))
    uc.mem_map(0x7000000,0x200000);uc.mem_map(stop,4096)
    uc.reg_write(UC_ARM64_REG_SP,0x71f0000);uc.reg_write(UC_ARM64_REG_LR,stop)
    uc.hook_add(UC_HOOK_CODE,lambda u,p,s,d:u.emu_stop(),begin=stop,end=stop)
    uc.emu_start(symbols['run'],0,timeout=180000000)
    import struct
    checks=struct.unpack('<Q',uc.mem_read(symbols['checks'],8))[0]
    failure=struct.unpack('<8Q',uc.mem_read(symbols['failure'],64))
    if uc.reg_read(UC_ARM64_REG_X0):raise AssertionError((checks,failure))
    result=dict(checks=checks,arm64=True,device=False,elf_sha256=hashlib.sha256((out/'probe.so').read_bytes()).hexdigest())
    (out/'result.json').write_text(json.dumps(result,indent=2));print(json.dumps(result))
if __name__=='__main__':main()
