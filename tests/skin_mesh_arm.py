"""NDK ARM64 mesh differential and dynamic instruction census, without a device.

Uses the same Unicorn ELF-loading approach as relay-gen101/lean/arm.py. Guest
arithmetic runs as compiled ARM64; only bulk libc byte operations are emulated.
"""
import argparse
from collections import Counter
import hashlib
import json
import re
from pathlib import Path
import struct
import subprocess
import sys

from capstone import Cs,CS_ARCH_ARM64,CS_MODE_ARM
from elftools.elf.elffile import ELFFile
from unicorn import Uc,UC_ARCH_ARM64,UC_MODE_ARM,UC_HOOK_CODE,UC_HOOK_MEM_READ,UC_HOOK_MEM_WRITE
from unicorn.arm64_const import *
from test_static_tls import ROOT
from test_skin_mesh_native import files
sys.path.insert(0,str(ROOT/'tools'))
from android_tools import CLANG

BASE=0x1000000
STACK=0x70000000
STOP=0x71000000
IMPORTS=STOP+0x1000
GUEST=0x2000000000


def build(edition,mutant=None,out=None,change=None):
    """`change` (old,new) edits the kernel source; the mode files are read from a variable, arm_mode() sets it."""
    out=out or ROOT/'build/relay-gen102/vert1/arm'/edition
    if mutant:out=out/(('trial-' if mutant=='scalar' else 'reject-')+mutant)
    out.mkdir(parents=True,exist_ok=True)
    staged=files(edition)
    if change:
        assert staged['math_actual.h'].count(change[0])==1,change
        staged['math_actual.h']=staged['math_actual.h'].replace(*change)
    staged['native_mode.h']='''#ifndef VOID_NATIVE_MODE_H
#define VOID_NATIVE_MODE_H
typedef int void_native_mode_cache;
#define VOID_NATIVE_MODE_CACHE_INIT (-1)
static int arm_original;
static inline int void_native_mode_get(void_native_mode_cache *cache,const char *filename,const char *log_format)
{ (void)cache;(void)log_format;return arm_original && !__builtin_strcmp(filename,"skin-vertices-original"); }
#endif
'''
    if mutant=='scalar':
        needle='#if defined(__aarch64__)\n    /* Stop at the first differing arity.'
        assert staged['math_actual.h'].count(needle)==1
        staged['math_actual.h']=staged['math_actual.h'].replace(needle,'#if 0\n    /* Stop at the first differing arity.')
    elif mutant:
        needle='transformed[b]=vqaddq_s16(vqaddq_s16(product[0],product[1]),product[2]);'
        replacement={'wrap':'transformed[b]=vaddq_s16(vaddq_s16(product[0],product[1]),product[2]);',
            'reassociate':'transformed[b]=vqaddq_s16(product[0],vqaddq_s16(product[1],product[2]));'}[mutant]
        assert staged['math_actual.h'].count(needle)==1
        staged['math_actual.h']=staged['math_actual.h'].replace(needle,replacement)
    probe=staged['probe.c']
    start=probe.index('static void record(unsigned kind)')
    end=probe.index('\n}',start)+2
    probe=probe[:start]+'static void record(unsigned kind){(void)kind;}'+probe[end:]
    probe=probe[:probe.index('int main(void)')]+r'''
__attribute__((visibility("default"))) void arm_setup(unsigned seed,int32_t count,unsigned alias,unsigned yp_value,unsigned arity) {
    policy=0;yp=yp_value;mesh_alias=alias;setup(seed,count,0);
    g_enter_idx=seed&1u?0xFFFFFFFEu:1020u;
    MEM32(BONE_VECTOR)=BONES2;
    for(unsigned i=0;i<256u*24u;i+=4)MEM32(BONES2+i)=random_next();
    for(unsigned i=0;i<(unsigned)count;i++)MEM32(VERTICES+20u*i+8)=random_next();
    if(arity) {
        const uint16_t indices[]={0,1,2,65535,3};
        for(unsigned j=0;j<5;j++) {
            uint32_t at=WEIGHT1+(uint32_t)indices[j]*24u;
            MEM8(at+16)=(uint8_t)random_next();
            MEM8(at+17)=arity==1?0:(uint8_t)(1u+random_next()%255u);
            MEM8(at+18)=arity==3?(uint8_t)(1u+random_next()%255u):0;
        }
    }
}
__attribute__((visibility("default"))) void arm_oracle(void){skin_oracle();}
__attribute__((visibility("default"))) void arm_mode(int original){arm_original=original;}
__attribute__((visibility("default"))) void arm_old(void){skin_benchmark();}
__attribute__((visibility("default"))) void arm_new(void){void_skin_native_combine();}
__attribute__((visibility("default"))) unsigned arm_pair_probe(unsigned seed,unsigned bones) {
    random_state=seed;
    const uint32_t m0[3]={BONES2,BONES2+24u,BONES2+48u};
    const uint32_t m1[3]={BONES2+72u,BONES2+96u,BONES2+120u};
    for(unsigned i=0;i<144;i+=4)MEM32(BONES2+i)=random_next();
    uint8_t w0[3],w1[3];
    for(unsigned i=0;i<3;i++){w0[i]=(uint8_t)random_next();w1[i]=(uint8_t)random_next();}
    skin_constants constants={((uint64_t)random_next()<<32)|random_next(),
        ((uint64_t)random_next()<<32)|random_next()};
    uint32_t p0=random_next(),p1=random_next();
    if(!seed||seed==UINT32_MAX) {
        p0=p1=0xA5000000u;
        constants.decode=0x8000800080008000ull;constants.pack=0x8080808080808080ull;
        for(unsigned i=0;i<144;i+=8)MEM64(BONES2+i)=0;
        for(unsigned i=0;i<3;i++){w0[i]=w1[i]=(uint8_t)i;MEM64(WEIGHT_TABLE+8u*i)=0;}
        if(!seed) {
            MEM64(m0[0])=MEM64(m1[0])=(bones==1?8192ull:1024ull)*0x0001000100010001ull;
            MEM64(WEIGHT_TABLE)=0x8000800080008000ull;
        } else {
            constants.pack=0x8000800080008000ull;
            for(unsigned b=0;b<bones;b++) {
                MEM64(m0[b])=MEM64(m1[b])=0x8000800080008000ull;
                MEM64(m0[b]+8)=MEM64(m1[b]+8)=0x8000800080008000ull;
                MEM64(m0[b]+16)=MEM64(m1[b]+16)=0x7FFF7FFF7FFF7FFFull;
                MEM64(WEIGHT_TABLE+8u*b)=0x7FFF7FFF7FFF7FFFull;
            }
        }
        MEM16(NORM_TABLE)=0x7FFF;
    }
    const skin_math_result a=skin_transform_packed(bones,p0,0,m0,0,g_mm,&constants,w0);
    const skin_math_result b=skin_transform_packed(bones,p1,0,m1,0,g_mm,&constants,w1);
    return skin_pair(bones,p0,p1,m0,m1,w0,w1,&constants)!=((uint64_t)a.packed|((uint64_t)b.packed<<32));
}
'''
    probe=probe.replace('#include "math_actual.h"',
        '#undef RECOMP_MEM_QUAL\n#define RECOMP_MEM_QUAL volatile\n#include "math_actual.h"',1)
    probe=probe.replace('static void callback(unsigned kind,unsigned pop)',
        'static __attribute__((noinline)) void callback(unsigned kind,unsigned pop)')
    probe=probe.replace('static void test_yield(void)',
        'static __attribute__((noinline)) void test_yield(void)')
    # c2 runs the one-bone native by default, while the other two remain lifted.
    oracle=staged['oracle.h']
    skin=oracle[oracle.index('void skin_oracle(void)'):]
    one=__import__('test_skin_native').MAPS[edition]['calls'][2]
    bench=skin.replace('void skin_oracle(void)','void skin_benchmark(void)',1)
    bench=bench.replace('RECOMP_CALL_P(sub_'+one+',','RECOMP_CALL_P(void_skin_math_one,')
    staged['oracle.h']=oracle+'\nvoid void_skin_math_one(void);\n'+bench
    # Production address generation, without the host fixture's bounds-check
    # branches. Map sparse guest pages in Unicorn instead of translating tables.
    probe=probe.replace('static uint8_t memory[MEMORY_BYTES];','')
    probe=probe.replace('#include "recomp_types.h"',
        '#include "recomp_types.h"\n#define memory (*(uint8_t (*)[MEMORY_BYTES])0x2000000000ull)',1)
    probe=probe.replace('#define VOID_GUEST_BASE ((uintptr_t)memory)',
        '#define VOID_GUEST_BASE 0x2000000000ull')
    probe=probe.replace('#define RECOMP_MEM_ADDR(va) checked_pointer((uint32_t)(va))',
        '#define RECOMP_MEM_ADDR(va) (VOID_GUEST_BASE+(uint32_t)(va))')
    probe=probe.replace('#define GPTR(va) checked_pointer((uint32_t)(va))',
        '#define GPTR(va) ((void *)(VOID_GUEST_BASE+(uint32_t)(va)))')
    staged['probe.c']=probe
    staged['instruction_math.h']=(ROOT/'android/runtime/instruction_math.h').read_text()
    for name,value in staged.items():(out/name).write_text(value)
    flags=['--target=aarch64-linux-android26','-O2','-fPIC','-fvisibility=hidden',
        '-fno-strict-aliasing','-fwrapv','-ffp-contract=off','-fno-math-errno',
        '-ffunction-sections','-fdata-sections']
    command=[str(CLANG),*flags,'-nostdlib','-shared','-Wl,-Bsymbolic','-Wl,--gc-sections',
        str(out/'probe.c'),'-o',str(out/'probe.so')]
    run=subprocess.run(command,capture_output=True,text=True)
    (out/'compile.log').write_text(run.stdout+run.stderr)
    if run.returncode:raise RuntimeError(run.stderr)
    return out


class Runner:
    def __init__(self,path,layout=None,event_names=None,stack_offset=0x1F0000):
        self.uc=Uc(UC_ARCH_ARM64,UC_MODE_ARM)
        self.symbols={};self.sizes={};self.imports={};pages=set();self.instructions={}
        dis=Cs(CS_ARCH_ARM64,CS_MODE_ARM)
        with path.open('rb') as f:
            elf=ELFFile(f)
            for seg in elf.iter_segments():
                if seg['p_type']!='PT_LOAD':continue
                start=BASE+seg['p_vaddr'];end=start+seg['p_memsz']
                for page in range(start&~4095,(end+4095)&~4095,4096):
                    if page not in pages:self.uc.mem_map(page,4096);pages.add(page)
                self.uc.mem_write(start,seg.data())
            for s in elf.get_section_by_name('.symtab').iter_symbols():
                if s['st_shndx']=='SHN_UNDEF':continue
                self.symbols[s.name]=BASE+s['st_value'];self.sizes[s.name]=s['st_size']
                if s['st_info']['type']=='STT_FUNC' and s['st_size']:
                    sec=elf.get_section(s['st_shndx']);at=s['st_value']-sec['sh_addr']
                    for ins in dis.disasm(sec.data()[at:at+s['st_size']],BASE+s['st_value']):
                        self.instructions[ins.address]=(ins.mnemonic,ins.op_str)
            self.uc.mem_map(IMPORTS,0x10000)
            for sec in elf.iter_sections():
                if sec['sh_type']!='SHT_RELA':continue
                for rel in sec.iter_relocations():
                    kind=rel['r_info_type'];value=0
                    if kind==1027:value=BASE+rel['r_addend']
                    elif kind in (1025,1026):
                        sym=elf.get_section(sec['sh_link']).get_symbol(rel['r_info_sym'])
                        if sym.name not in self.imports:self.imports[sym.name]=IMPORTS+16*len(self.imports)
                        value=self.imports[sym.name]
                    else:raise AssertionError(('unsupported relocation',kind))
                    self.uc.mem_write(BASE+rel['r_offset'],struct.pack('<Q',value))
        probe=(path.parent/'probe.c').read_text()
        self.symbols['memory']=GUEST;self.sizes['memory']=0x200000
        if layout is None:
            layout=[(name,int(re.search(r'#define '+define+r' (0x[0-9A-Fa-f]+)',probe)[1],16),size)
                for name,define,size in [('guest_norm','NORM_TABLE',0x8000),
                ('guest_weight','WEIGHT_TABLE',0x800),('guest_scratch','SCRATCH_VA',12)]]
        for name,address,size in layout:
            self.symbols[name]=GUEST+address;self.sizes[name]=size
        for name in ('memory',*[n for n,_,_ in layout]):
            start=self.symbols[name];end=start+self.sizes[name]
            for page in range(start&~4095,(end+4095)&~4095,4096):
                if page not in pages:self.uc.mem_map(page,4096);pages.add(page)
        self.uc.mem_map(STACK,0x200000);self.uc.mem_map(STOP,4096)
        self.uc.hook_add(UC_HOOK_CODE,self.stop,begin=STOP,end=STOP)
        for name,at in self.imports.items():self.uc.hook_add(UC_HOOK_CODE,self.libc,name,begin=at,end=at)
        self.events=[];self.stopped=False
        for name in event_names or ('callback','test_yield'):
            if name not in self.symbols:continue
            at=self.symbols[name]
            self.uc.hook_add(UC_HOOK_CODE,self.event,name,begin=at,end=at)
        names=['g_eax','g_ecx','g_edx','g_ebx','g_esp','g_ebp','g_esi','g_edi',
            'g_flag_k','g_flag_a','g_flag_b','g_flag_cf','g_backedges','g_cur_func',
            'g_enter_trace','g_enter_idx','g_mm','g_xmm','g_mxcsr','g_st_win',
            'g_st_i64_win','g_fp_sp','g_fp_top','void_fpu_cmp','g_fpu_cw',
            'g_fpu_sw','g_fpu_tw','g_fpu_top_bias','g_fp_round_mask','g_fp_store_mask']
        self.state_names=names+[n for n in ('callbacks','yields',*[n for n,_,_ in layout]) if n in self.symbols]
        self.stack_offset=stack_offset
        self.counting=False;self.counts=Counter();self.current=None;self.memory_category=False
        self.count_hooks=[]

    def stop(self,uc,pc,size,user):self.stopped=True;uc.emu_stop()

    def libc(self,uc,pc,size,name):
        args=[uc.reg_read(UC_ARM64_REG_X0+i) for i in range(3)]
        if name in ('memcpy','memmove'):
            uc.mem_write(args[0],bytes(uc.mem_read(args[1],args[2])));uc.reg_write(UC_ARM64_REG_X0,args[0])
        elif name=='memset':
            uc.mem_write(args[0],bytes([args[1]&255])*args[2]);uc.reg_write(UC_ARM64_REG_X0,args[0])
        else:raise AssertionError(('unexpected libc call',name,args))
        uc.reg_write(UC_ARM64_REG_PC,uc.reg_read(UC_ARM64_REG_LR))

    def snapshot(self):
        return {n:bytes(self.uc.mem_read(self.symbols[n],self.sizes[n])) for n in self.state_names+['memory']}

    def restore(self,state):
        for n,b in state.items():self.uc.mem_write(self.symbols[n],b)

    def event(self,uc,pc,size,name):
        self.events.append((name,self.snapshot()))

    def call(self,name,*args):
        self.uc.reg_write(UC_ARM64_REG_SP,STACK+0x1F0000);self.uc.reg_write(UC_ARM64_REG_LR,STOP)
        self.uc.reg_write(UC_ARM64_REG_FPCR,0);self.uc.reg_write(UC_ARM64_REG_FPSR,0)
        for i,v in enumerate(args):self.uc.reg_write(UC_ARM64_REG_X0+i,v&0xFFFFFFFF)
        self.stopped=False
        self.uc.emu_start(self.symbols[name],0,count=10000000)
        if not self.stopped:raise AssertionError(('instruction budget',name))

    def count_code(self,uc,pc,size,user):
        if not self.counting or pc==STOP:return
        mnemonic,op=self.instructions.get(pc,('unknown',''))
        if mnemonic.startswith('b.') or mnemonic in ('b','bl','blr','br','cbz','cbnz','tbz','tbnz','cmp','cmn','tst','ccmp','ccmn','csel','cset','ret'):
            category='checks_control'
        elif mnemonic.startswith(('ld','st')):category='loads_stores'
        elif mnemonic=='fmov' or mnemonic=='mov' and re.search(r'\b[vdshq][0-9]',op):category='mmx_moves'
        elif op.startswith('v') or mnemonic in ('smull','shrn','shrn2','addp','sqadd','zip1','zip2'):
            category='packed_arithmetic'
        else:category='scalar_arithmetic_address'
        self.counts[category]+=1;self.current=category;self.memory_category=False

    def count_memory(self,uc,access,address,size,value,user):
        if not self.counting or self.memory_category:return
        mm=self.symbols['g_mm'];sp=self.symbols['memory']+self.stack_offset
        if mm<=address<mm+64:category='mmx_state'
        elif any(self.symbols[n]<=address<self.symbols[n]+4 for n in self.state_names[:8]):category='guest_call_protocol'
        elif sp-0x100<=address<sp+0x100:category='guest_call_protocol'
        else:return
        self.counts[self.current]-=1;self.counts[category]+=1;self.memory_category=True

    def enable_counting(self):
        self.count_hooks=[self.uc.hook_add(UC_HOOK_CODE,self.count_code),
            self.uc.hook_add(UC_HOOK_MEM_READ|UC_HOOK_MEM_WRITE,self.count_memory)]


def difference(a,b,label):
    keys=[n for n in a if a[n]!=b[n]]
    if keys:
        details={n:next((i,a[n][i:i+8].hex(),b[n][i:i+8].hex()) for i in range(0,len(a[n]),4) if a[n][i:i+4]!=b[n][i:i+4]) for n in keys}
        raise AssertionError((label,details))


def main():
    parser=argparse.ArgumentParser();parser.add_argument('edition',choices=['toe','vanilla','hof']);parser.add_argument('--reuse',action='store_true');parser.add_argument('--reject-mutants',action='store_true');parser.add_argument('--scalar',action='store_true');parser.add_argument('--original',action='store_true')
    args=parser.parse_args();out=ROOT/'build/relay-gen102/vert1/arm'/args.edition
    if not args.reuse:out=build(args.edition,'scalar' if args.scalar else None)
    runner=Runner(out/'probe.so');checks=0;runner.call('arm_mode',int(args.original))
    if args.reject_mutants:
        rejected=[]
        for mutant in ('wrap','reassociate'):
            bad=Runner(build(args.edition,mutant)/'probe.so');bad.call('arm_setup',977,3,0,0,3)
            for seed in (0xFFFFFFFF,0,*range(1,513)):
                for bones in (1,2,3):
                    case_seed=seed if seed in (0,0xFFFFFFFF) else seed*977
                    bad.call('arm_pair_probe',case_seed,bones)
                    if bad.uc.reg_read(UC_ARM64_REG_X0):break
                else:continue
                rejected.append(dict(mutant=mutant,seed=case_seed,bones=bones));break
            else:raise AssertionError(('mutant survived',mutant))
        (out/'rejections.json').write_text(json.dumps(rejected,indent=2)+'\n')
        print('PASS ARM64 NEON rejection controls',rejected,flush=True)
        return
    for seed in range(1,49):
        for count in (0,1,2,3,7,17,31):
            runner.call('arm_setup',seed*977,count,seed%4,seed%3,seed%4)
            if((seed+count)%3==0):runner.uc.mem_write(runner.symbols['recomp_yield_hook'],bytes(8))
            initial=runner.snapshot();expected_events=None;expected=None
            for name in ('arm_oracle','arm_new'):
                runner.restore(initial);runner.events=[];runner.call(name)
                state=runner.snapshot()
                if expected is None:expected=state;expected_events=list(runner.events)
                else:
                    difference(expected,state,(seed,count,'exit'))
                    if len(runner.events)!=len(expected_events):raise AssertionError('event count')
                    for i,(old,new) in enumerate(zip(expected_events,runner.events)):
                        if old[0]!=new[0]:raise AssertionError('event order')
                        difference(old[1],new[1],(seed,count,'event',i,old[0]))
                    checks+=1
    print(args.edition,'PASS',checks,'ARM64 full-state meshes',flush=True)
    for seed in range(1,513):
        for bones in (1,2,3):
            runner.call('arm_pair_probe',seed*977,bones)
            if runner.uc.reg_read(UC_ARM64_REG_X0):raise AssertionError(('pair arithmetic',seed,bones))
    for seed in (0,0xFFFFFFFF):
        for bones in (1,2,3):
            runner.call('arm_pair_probe',seed,bones)
            if runner.uc.reg_read(UC_ARM64_REG_X0):raise AssertionError(('pair targeted edge',seed,bones))
    print(args.edition,'PASS 1542 arbitrary-constant/random-matrix/overflow/saturation NEON pairs',flush=True)
    runner.enable_counting();bench=[]
    for arity in (1,2,3,0):
        runner.call('arm_setup',977,257,0,0,arity)
        runner.uc.mem_write(runner.symbols['recomp_yield_hook'],bytes(8))
        initial=runner.snapshot()
        expected=None
        for name in ('arm_old','arm_new'):
            runner.restore(initial);runner.events=[];runner.counts=Counter();runner.counting=True
            runner.call(name);runner.counting=False
            if expected is None:expected=runner.snapshot()
            else:difference(expected,runner.snapshot(),('benchmark',arity))
            counts={k:v for k,v in runner.counts.items() if v}
            bench.append(dict(arity=arity,path=name,instructions=sum(counts.values()),vertices=257,
                instructions_per_vertex=sum(counts.values())/257,categories=counts))
    result=dict(edition=args.edition,checks=checks,pair_checks=1542,benchmark=bench,
        elf_sha256=hashlib.sha256((out/'probe.so').read_bytes()).hexdigest(),
        note='c2-shaped old: generated mesh, default native one-bone, lifted two/three; new fused native mesh. TRACE enabled; no hardware timing.')
    (out/'result.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result,indent=2),flush=True)


if __name__=='__main__':main()
