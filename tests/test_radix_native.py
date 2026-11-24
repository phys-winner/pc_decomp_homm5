"""android/host/radix_native.c against the production body of 0x008800B0 (Tribes of the East) and of its
legacy twins, 1.6's 0x008C7930 and 2.1's 0x008613A0 (the kernel copy of each engine: tools/port_patches.py
adapt_host_source with the contract's addresses).

The oracle is the exact body tools/build_android.py compiles (override_source: protocol, x87, separate
guest memory, the localized back-edge counter). The kernel is that body with a native fast path for the
bucket loops. Both run on the same restored state; the probe compares the GPRs, the lazy flags, the
back-edge counter, the trace ring, every allocator/free/hand-over call with its registers and the whole
1 MiB guest arena. Cases: permutations (identity and shuffled), every mode (0, 1, 2, others), shifts,
negative keys, counters at and around the hand-over threshold, invalid indices and a temporary
overlapping the keys (both must take the original loops), with and without the yield hook.
"""
import json
from pathlib import Path
import subprocess
import sys
import unittest

from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT

HERE = ROOT / "build/tests/radix-native"
SOURCE = ROOT / "android/host/radix_native.c"
# The generated file of each engine's radix pass.
GENERATED = {"toe": "game_0356.c", "vanilla": "game_0393.c", "hof": "game_0361.c"}
# The ToE addresses the probe names (the pass, its allocator calls); a legacy engine's are its contract's.
NAMES = ("008800B0", "008791F0", "00879240")

EXTRACT = r'''
import json, re, sys
from pathlib import Path
sys.path.insert(0, str(Path.cwd() / "tools"))
import build_android as builder
from editions import generated_root
edition, name, function = sys.argv[2], sys.argv[3], sys.argv[4]
builder.configure_edition(edition)
builder.PGO_USE = True
builder.OUT = Path(sys.argv[1])
prepared, _ = builder.override_source(generated_root(edition) / "game-x86" / name, local_xmm=True)
text = prepared.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
start = text.index("void sub_%s(void) {" % function)
# the macro block in force for the body (local back-edge counter, separate guest memory)
prelude = text.rfind("\n}\n", 0, start)
head = text[prelude + 3:start] if prelude >= 0 else ""
end = text.index("\n}\n", start) + 3
print(json.dumps({"head": head, "body": text[start:end]}))
'''

HOST_SHIM = r'''#include "recomp_types.h"
int void_vm_readable(uint32_t address, uint32_t size);
int void_vm_writable(uint32_t address, uint32_t size);
const char *void_data_dir(void);
void void_log(const char *format, ...);
'''

PROBE = r'''
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp_types.h"
uint32_t g_eax,g_ecx,g_edx,g_ebx,g_esp,g_esi,g_edi,g_ebp;
uint32_t g_flag_k,g_flag_a,g_flag_b,g_flag_cf,g_cur_func,g_backedges;
uint32_t g_enter_trace[1024],g_enter_idx;
void (*recomp_yield_hook)(void);
enum { BASE=0x20000000u, SPAN=0x100000u, SP=BASE+0x80000u, VEC=BASE+0x1000u, KEYS=BASE+0x20000u,
       SCRATCH=BASE+0x40000u, OBJECT=BASE+0x90000u };
int void_vm_readable(uint32_t a, uint32_t n){return a>=BASE&&(uint64_t)a+n<=(uint64_t)BASE+SPAN;}
int void_vm_writable(uint32_t a, uint32_t n){return void_vm_readable(a,n);}
const char *void_data_dir(void){return ".";}
void void_log(const char *f, ...){va_list a;va_start(a,f);vfprintf(stdout,f,a);va_end(a);printf("\n");}
typedef struct {uint32_t regs[8],flags[4],cur,counter,enter;uint32_t trace[1024];} state;
typedef struct {unsigned kind;state s;uint8_t *memory;} event;
static event recorded[2][64];
static unsigned recorded_n[2],run_index;
static uint32_t scratch=SCRATCH;
static void take(state *s){
    memset(s,0,sizeof *s);
    uint32_t r[]={g_eax,g_ecx,g_edx,g_ebx,g_esp,g_esi,g_edi,g_ebp},f[]={g_flag_k,g_flag_a,g_flag_b,g_flag_cf};
    memcpy(s->regs,r,sizeof r);memcpy(s->flags,f,sizeof f);
    s->cur=g_cur_func;s->counter=g_backedges;s->enter=g_enter_idx;memcpy(s->trace,g_enter_trace,sizeof s->trace);
}
static void record(unsigned kind){
    unsigned *n=&recorded_n[run_index];assert(*n<64);
    event *e=&recorded[run_index][(*n)++];e->kind=kind;take(&e->s);
    e->memory=malloc(SPAN);assert(e->memory);memcpy(e->memory,(void*)(uintptr_t)BASE,SPAN);
}
void sub_008791F0(void){record(1);g_eax=scratch;g_ecx^=0x13572468u;g_edx=0x2468ACE0u;g_backedges+=23;
    g_flag_k=FK_ADD;g_flag_a=g_eax;g_flag_b=1;g_flag_cf=0;g_esp+=4;}
void sub_00879240(void){record(2);g_eax=0x77AA55CCu;g_ecx=0x11112222u;g_edx^=0x0F0F0F0Fu;g_backedges+=17;
    g_flag_k=FK_TEST;g_flag_a=3;g_flag_b=5;g_flag_cf=1;g_esp+=4;}
void sub_008800B0(void){record(9);assert(!"the original entry is not called by the kernel");}
static void yield(void){record(3);g_backedges=7;}
void oracle_sort(void);
void void_radix_pass(void);
static uint32_t rng=0x9E3779B9u;
static uint32_t next_random(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
static void initialize(unsigned n,uint32_t mode,uint32_t shift,unsigned order,uint32_t counter,uint32_t seed){
    memset((void*)(uintptr_t)BASE,0xA5,SPAN);
    rng=seed|1u;
    for(unsigned i=0;i<n;++i){MEM32(VEC+i*4)=i;MEM32(KEYS+i*4)=next_random();}
    if(order==1||order>=3)for(unsigned i=n;i>1;--i){unsigned j=next_random()%i;uint32_t t=MEM32(VEC+(i-1)*4);MEM32(VEC+(i-1)*4)=MEM32(VEC+j*4);MEM32(VEC+j*4)=t;}
    if(order==3&&n>2)MEM32(VEC+(n/2)*4)=n+5;               /* an index past the keys: original loops */
    MEM32(OBJECT)=VEC;MEM32(OBJECT+4)=VEC+n*4;
    MEM32(SP)=RECOMP_RETADDR;MEM32(SP+4)=OBJECT;MEM32(SP+8)=mode;
    g_eax=0xEE112233u;g_ecx=shift;g_edx=KEYS;g_ebx=0x1234u;g_esp=SP;g_esi=0x5678u;g_edi=0x9ABCu;g_ebp=0xDEF0u;
    g_flag_k=FK_CMP;g_flag_a=5;g_flag_b=7;g_flag_cf=1;g_cur_func=0;
    memset(g_enter_trace,0x5A,sizeof g_enter_trace);g_enter_idx=0;g_backedges=counter;
}
static int compare(unsigned n,uint32_t mode,uint32_t shift,unsigned order,uint32_t counter,int hook,uint32_t seed,uint32_t temp){
    static uint8_t expected[SPAN];
    state a,b;
    for(unsigned r=0;r<2;++r){for(unsigned i=0;i<recorded_n[r];++i)free(recorded[r][i].memory);recorded_n[r]=0;}
    scratch=temp;recomp_yield_hook=hook?yield:NULL;
    run_index=0;initialize(n,mode,shift,order,counter,seed);oracle_sort();take(&a);memcpy(expected,(void*)(uintptr_t)BASE,SPAN);
    run_index=1;initialize(n,mode,shift,order,counter,seed);void_radix_pass();take(&b);
    int bad=memcmp(&a,&b,sizeof a)||memcmp(expected,(void*)(uintptr_t)BASE,SPAN)||recorded_n[0]!=recorded_n[1];
    for(unsigned i=0;!bad&&i<recorded_n[0];++i)
        bad=recorded[0][i].kind!=recorded[1][i].kind||memcmp(&recorded[0][i].s,&recorded[1][i].s,sizeof(state))||
            memcmp(recorded[0][i].memory,recorded[1][i].memory,SPAN);
    if(bad){
        fprintf(stderr,"DIFFERENTIAL FAIL n%u mode%u shift%u order%u counter%u hook%d seed%u temp%08x events%u/%u\n",
                n,mode,shift,order,counter,hook,seed,temp,recorded_n[0],recorded_n[1]);
        for(unsigned i=0;i<8;i++)if(a.regs[i]!=b.regs[i])fprintf(stderr,"reg%u %08x/%08x\n",i,a.regs[i],b.regs[i]);
        for(unsigned i=0;i<4;i++)if(a.flags[i]!=b.flags[i])fprintf(stderr,"flag%u %08x/%08x\n",i,a.flags[i],b.flags[i]);
        if(a.counter!=b.counter)fprintf(stderr,"counter %u/%u\n",a.counter,b.counter);
        for(unsigned i=0;i<SPAN;i++)if(expected[i]!=((uint8_t*)(uintptr_t)BASE)[i]){fprintf(stderr,"memory %08x %02x/%02x\n",BASE+i,expected[i],((uint8_t*)(uintptr_t)BASE)[i]);break;}
        return 1;
    }
    return 0;
}
int main(void){
    assert(VirtualAlloc((void*)(uintptr_t)BASE,SPAN,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE)==(void*)(uintptr_t)BASE);
    const unsigned ns[]={0,1,2,3,31,32,33,255,256,257,1000,4096};
    const uint32_t modes[]={0,1,2,3,0xFFFFFFFFu};
    const uint32_t shifts[]={8,16,24,0,31,40};
    unsigned cases=0,fast_boundary=0;
    for(unsigned a=0;a<sizeof ns/sizeof*ns;++a)for(unsigned m=0;m<5;++m)for(unsigned s=0;s<6;++s)for(unsigned order=0;order<4;++order)
    for(unsigned h=0;h<2;++h){
        unsigned n=ns[a];uint32_t mode=modes[m];
        uint32_t total=2u*n+(mode<=2u?256u:0u);
        /* counters: far from the hand-over, at the last value the native loops take, the first they leave */
        /* the allocator stub counts 23 before the loops */
        uint32_t counters[3]={0,0x10000u-1u-total-23u,0x10000u-total-23u};
        for(unsigned c=0;c<3;++c){
            uint32_t counter=counters[c];
            if(counter>0x10000u)continue;
            if(compare(n,mode,shifts[s],order,counter,h,a*131u+m*17u+s*7u+order*3u+c+1u,SCRATCH))return 1;
            ++cases;if(c==1&&h)++fast_boundary;
        }
    }
    /* a temporary overlapping the keys (its writes change later buckets): the original loops */
    for(unsigned order=0;order<2;++order)for(uint32_t mode=0;mode<3;++mode){
        if(compare(64,mode,16,order,0,0,77u+mode,KEYS+32u))return 1;
        ++cases;
    }
    printf("PASS %u radix cases (%u at the hand-over boundary); GPR/lazy flags/counter/trace/events and 1 MiB guest bytes\n",cases,fast_boundary);
    return 0;
}
'''


def names(edition):
    """The probe's three function names in an engine."""
    if edition == "toe":
        return {name: name for name in NAMES}
    sys.path.insert(0, str(ROOT / "tools"))
    from port_patches import load_contract
    addresses = load_contract(edition)["addresses"]
    return {name: addresses[name] for name in NAMES}


def production_body(out, edition="toe"):
    result = subprocess.run([sys.executable, "-X", "utf8", "-c", EXTRACT, str(out / "prepared"), edition,
                             GENERATED[edition], names(edition)["008800B0"]], cwd=ROOT,
                            capture_output=True, text=True, timeout=600)
    if result.returncode:
        raise AssertionError(result.stdout + result.stderr)
    return json.loads(result.stdout)


def kernel_source(mutant=None, edition="toe", out=None):
    """The engine's kernel: the source, or a legacy engine's adapted copy (its addresses)."""
    source = SOURCE
    if edition != "toe":
        sys.path.insert(0, str(ROOT / "tools"))
        from port_patches import adapt_host_source
        source, _ = adapt_host_source(SOURCE, out, edition)
    text = source.read_text(encoding="utf-8")
    if mutant:
        old, new = mutant
        assert text.count(old) == 1, old
        text = text.replace(old, new, 1)
    return text


def run(out, mutant=None, x86=True, edition="toe"):
    out.mkdir(parents=True, exist_ok=True)
    extracted = production_body(out, edition)
    name = names(edition)
    oracle = (extracted["head"] + extracted["body"]).replace("void sub_%s(void) {" % name["008800B0"],
                                                             "void oracle_sort(void) {", 1)
    probe = PROBE
    for toe, mapped in name.items():
        probe = probe.replace("sub_" + toe, "sub_" + mapped)
    files = {
        "recomp_types.h": pc_header((ROOT / "android/runtime/recomp_types.h").read_text()),
        "host.h": HOST_SHIM,
        "native_mode.h": (ROOT / "android/host/native_mode.h").read_text(encoding="utf-8"),
        "oracle.c": '#include "recomp_types.h"\nvoid sub_%s(void),sub_%s(void);\n' % (name["008791F0"], name["00879240"])
                    + oracle,
        "kernel.c": kernel_source(mutant, edition, out),
        "probe.c": probe,
    }
    for name, text in files.items():
        (out / name).write_text(text, encoding="utf-8")
    arch = "x86" if x86 else "x64"
    env, linker = environment(arch)
    flags = [CLANG, "/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS",
             f"/clang:--target={'i686' if x86 else 'x86_64'}-pc-windows-msvc", "/clang:-fno-strict-aliasing",
             "/clang:-fwrapv", "/clang:-ffp-contract=off", "/DVOID_GUEST_BASE=0", "/DRECOMP_X87_WINDOW", "/DRECOMP_TRACE"]
    for name in ("oracle", "kernel"):
        command([*flags, "/DRECOMP_GENERATED_CODE", "/DRECOMP_LOCAL_REGS", "/DRECOMP_PLAIN_MEMORY", "/c", name + ".c",
                 "/Fo" + name + ".obj"], out, env)
    command([*flags, "/c", "probe.c", "/Foprobe.obj"], out, env)
    command([linker, "/nologo", "probe.obj", "oracle.obj", "kernel.obj", "/OUT:probe.exe", "/BASE:0x70000000",
             "/DYNAMICBASE:NO", "/FIXED", "/STACK:4194304"], out, env)
    return command([out / "probe.exe"], out, env, check=False)


class RadixNativeTest(unittest.TestCase):
    def test_production_oracle(self):
        result = run(HERE / "exact")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("PASS", result.stdout)
        print(result.stdout.strip())

    def test_legacy_production_oracles(self):
        # Heroes V 1.6 and Hammers of Fate 2.1: their own production bodies against their kernel copies.
        for edition in ("vanilla", "hof"):
            with self.subTest(edition=edition):
                result = run(HERE / ("exact-" + edition), edition=edition)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("PASS", result.stdout)
                print(edition, result.stdout.strip())

    def test_reject_logical_shift(self):
        result = run(HERE / "mutant-shift", ("((uint32_t)((int32_t)key[idx] >> shift))", "((uint32_t)(key[idx] >> shift))"))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("DIFFERENTIAL FAIL", result.stderr)

    def test_reject_counter_without_outer_loops(self):
        result = run(HERE / "mutant-counter", ("written + outer : 0u", "written : 0u"))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("DIFFERENTIAL FAIL", result.stderr)

    def test_reject_budget_off_by_one(self):
        result = run(HERE / "mutant-budget", ("total >= (uint64_t)(RECOMP_YIELD_EVERY - RECOMP_BACKEDGE_COUNTER)",
                                              "total > (uint64_t)(RECOMP_YIELD_EVERY - RECOMP_BACKEDGE_COUNTER)"))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("DIFFERENTIAL FAIL", result.stderr)


if __name__ == "__main__":
    unittest.main()
