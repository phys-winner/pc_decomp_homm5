"""Full physical-state old/new ARM64 lighting differential and instruction count."""
import argparse
import json
from pathlib import Path
import subprocess
from collections import Counter
from skin_mesh_arm import Runner,difference,ROOT,CLANG
from test_vertex_native import VertexNativeTest,ADDRESSES


def build(edition,label,source):
    VertexNativeTest.setUpClass();test=VertexNativeTest()
    staged=test.probe(edition,'vert1-arm-'+edition+'-'+label,source=source,arch='arm64')
    out=ROOT/'build/relay-gen102/vert1/vertex-arm'/edition/label
    out.mkdir(parents=True,exist_ok=True)
    for name in ('oracle.h','names.h','model.h','instruction_math.h','recomp_types.h','native.c','native_mode.h'):
        (out/name).write_bytes((staged/name).read_bytes())
    probe=(staged/'probe.c').read_text()
    start=probe.index('static void record(unsigned kind)')
    end=probe.index('\n}',start)+2
    probe=probe[:start]+'static void record(unsigned kind){(void)kind;}'+probe[end:]
    probe=probe[:probe.index('int main(int argc,char **argv)')]+r'''
__attribute__((visibility("default"))) void arm_setup(unsigned kind,unsigned seed,unsigned alias,unsigned count) {
    bench_n=count;benchmarking=1;
    if(kind==0)setup_point(seed,alias);else setup_light(seed,alias);
    if(count){recomp_yield_hook=NULL;g_backedges=0;callee_policy=0;}
}
__attribute__((visibility("default"))) void arm_run(unsigned kind) {
    if(kind==0)void_vertex_point();else void_vertex_light();
}
#include "native.c"
'''
    probe=probe.replace('uint8_t memory[MEMORY_BYTES];','')
    probe=probe.replace('#define VOID_GUEST_BASE ((uintptr_t)memory)',
        '#define VOID_GUEST_BASE 0x2000000000ull')
    probe=probe.replace('#include "recomp_types.h"',
        '#include "recomp_types.h"\n#define memory (*(uint8_t (*)[MEMORY_BYTES])0x2000000000ull)',1)
    probe=probe.replace('uintptr_t memory, unsigned bytes','uintptr_t guest_address, unsigned bytes')
    probe=probe.replace('(void)memory;','(void)guest_address;')
    probe=probe.replace('struct timespec t;timespec_get(&t,TIME_UTC);return (double)t.tv_sec+t.tv_nsec*1e-9;',
        'return 0.0;')
    (out/'probe.c').write_text(probe)
    (out/'host.h').write_text('#include "recomp_types.h"\n')
    flags=['--target=aarch64-linux-android26','-O2','-fPIC','-fvisibility=hidden',
        '-fno-strict-aliasing','-fwrapv','-ffp-contract=off','-fno-math-errno',
        '-ffunction-sections','-fdata-sections']
    run=subprocess.run([str(CLANG),*flags,'-nostdlib','-shared','-Wl,-Bsymbolic',
        '-Wl,--gc-sections',str(out/'probe.c'),'-o',str(out/'probe.so')],capture_output=True,text=True)
    (out/'compile.log').write_text(run.stdout+run.stderr)
    if run.returncode:raise RuntimeError(run.stderr)
    return out


def main():
    p=argparse.ArgumentParser();p.add_argument('edition',choices=['toe','vanilla','hof']);a=p.parse_args()
    out=ROOT/'build/relay-gen102/vert1';mapping=ADDRESSES[a.edition]
    layout=[(name,int(mapping[address],16)&~0xFFFF,0x10000) for name,address in
        [('guest_norm','010C5990'),('guest_weight','00E951A0'),('guest_scratch','00E12F24')]]
    events=['test_yield',*['sub_'+mapping[n] for n in ('00738840','00CF8AC0','00CF88F0')]]
    runners=[]
    for label,source in [('old',(out/'baseline/vertex_native.c').read_text()),
            ('new',(ROOT/'android/host/vertex_native.c').read_text())]:
        path=build(a.edition,label,source)
        runners.append(Runner(path/'probe.so',layout,events,0x80000))
    checks=0
    for kind in (0,1):
        for seed in range(1,65):
            initial=None;expected=None;events_old=None
            for r in runners:
                r.call('arm_setup',kind,seed*977,seed%(9 if kind==0 else 8),0)
                if initial is None:initial=r.snapshot()
                else:r.restore(initial)
                r.events=[];r.call('arm_run',kind)
                if expected is None:expected=r.snapshot();events_old=r.events
                else:
                    difference(expected,r.snapshot(),(kind,seed,'exit'))
                    if len(r.events)!=len(events_old):raise AssertionError('event count')
                    for i,(before,after) in enumerate(zip(events_old,r.events)):
                        if before[0]!=after[0]:raise AssertionError('event order')
                        difference(before[1],after[1],(kind,seed,'event',i))
                    checks+=1
    print(a.edition,'PASS',checks,'ARM64 lighting cases, full physical FP/guest state',flush=True)
    for r in runners:r.enable_counting()
    results=[]
    for kind in (0,1):
        expected=None
        for label,r in zip(('old','new'),runners):
            r.call('arm_setup',kind,977,0,400);r.events=[]
            r.counts=Counter();r.counting=True;r.call('arm_run',kind);r.counting=False
            if expected is None:expected=r.snapshot()
            else:difference(expected,r.snapshot(),('benchmark',kind))
            counts={k:v for k,v in r.counts.items() if v}
            results.append(dict(kind=['point','light'][kind],path=label,vertices=400,
                instructions=sum(counts.values()),instructions_per_vertex=sum(counts.values())/400,
                categories=counts))
    result=dict(edition=a.edition,checks=checks,benchmark=results)
    (out/'vertex-arm'/a.edition/'result.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result,indent=2),flush=True)


if __name__=='__main__':main()
