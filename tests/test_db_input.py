"""Full input aggregation oracle versus the disabled-binding batching seam."""
import sys
import unittest
from test_db_native import PREFIX, PROBE
from test_static_tls import ROOT
from test_d3d_lifecycle import function
from test_mmx_packed import CLANG, command, environment, pc_header
sys.path.insert(0, str(ROOT / "tools"))
import build_android as builder

MODEL = r'''
static uint32_t yield_poke,large_case,helper_calls,untimed_hits;
static void test_yield(void){record(9);if(!large_case)MEM8(yield_poke)^=1;g_flag_k=FK_ADD;g_flag_a=17;g_flag_b=19;g_flag_cf=0;}
void sub_006FA080(void){abort();}
void sub_00D11A46(void){abort();}
void sub_00C44170(void){record(3);uint32_t p=MEM32(g_esp+4);MEM32(p)=0x10000;g_eax=p;g_ecx=0xA1;g_edx=0xA2;g_esp+=8;}
void sub_006BCBC0(void){record(4);MEM32(g_ecx)=0;g_eax=0;g_edx=0xB1;g_esp+=4;}
void sub_00D11B20(void){
 record(5);uint64_t a=MEM64(g_esp+4),b=MEM64(g_esp+12),r=a*b;
 g_eax=(uint32_t)r;g_edx=(uint32_t)(r>>32);g_ecx=(uint32_t)b;g_esp+=20;
}
/* HELPER */
/* ORACLE */
/* NATIVE */
static uint8_t input[MEMORY_BYTES],expected_memory[MEMORY_BYTES];
static state initial,expected_state;static event expected_events[MAX_EVENTS];
static void restore(void){
 memcpy(memory,input,MEMORY_BYTES);const state*s=&initial;
 g_eax=s->regs[0];g_ecx=s->regs[1];g_edx=s->regs[2];g_ebx=s->regs[3];g_esp=s->regs[4];g_ebp=s->regs[5];g_esi=s->regs[6];g_edi=s->regs[7];
 g_flag_k=s->flags[0];g_flag_a=s->flags[1];g_flag_b=s->flags[2];g_flag_cf=s->flags[3];
 g_backedges=s->backedges;g_cur_func=s->cur;g_enter_idx=s->trace_index;memcpy(g_enter_trace,s->trace,sizeof s->trace);events=0;
}
int main(void){
 unsigned cases=0,handovers=0;
 for(unsigned seed=1;seed<=160;++seed){
  random_state=seed;memset(memory,0,MEMORY_BYTES);memset(g_enter_trace,0,sizeof g_enter_trace);
  g_eax=rnd();g_ecx=rnd();g_edx=rnd();g_ebx=rnd();g_esp=0x80000;g_ebp=rnd();g_esi=rnd();g_edi=rnd();
  g_flag_k=FK_CMP;g_flag_a=rnd();g_flag_b=rnd();g_flag_cf=rnd()&1;g_cur_func=0;g_enter_idx=3;
  g_backedges=seed%65;recomp_yield_hook=seed%3?NULL:test_yield;
  g_fp_top=g_fp_sp=0;g_fpu_cw=0xC7F;g_fp_round_mask=g_fp_store_mask=~0ull;
  MEM32(0xFD2DD8)=1;MEM32(g_esp)=RECOMP_RETADDR;MEM32(g_esp+4)=1000000+seed*1000;
  MEM32(0x10000)=0;MEM32(0x10024)=0x11000;MEMF(0x10020)=1;MEM32(0x1001C)=500000;
  MEMF(0xE14128)=0.00001f;MEMF(0xE0A7E8)=4294967296.f;MEMF(0xE12F00)=0.0009765625f;
  large_case=seed==129||seed==130;unsigned count=large_case?5000:seed%65,stride=large_case?16:0xB0;MEM32(0x11000)=count?0x12000:0x11000;
  for(unsigned i=0;i<count;++i){uint32_t p=0x12000+i*stride;MEM32(p)=i+1==count?0x11000:p+stride;
   if(large_case){MEM8(p+0xD)=1;continue;}
   MEM8(p+0xD)=seed%4?1:(uint8_t)(rnd()%2);MEM8(p+0xC)=(uint8_t)(rnd()%2);
   MEM32(p+0x40)=rnd()%100;MEM32(p+0x50)=500000;MEM8(p+0x38)=(uint8_t)(rnd()%2);MEM64(p+0x48)=rnd()%100;
   MEM32(p+0x60)=rnd()%100;MEM32(p+0x70)=500000;MEM8(p+0x58)=(uint8_t)(rnd()%2);MEM64(p+0x68)=rnd()%100;
   MEM32(p+0x90)=rnd()%100;MEM64(p+0x98)=rnd()%100;MEM32(p+0xA0)=500000;
   if(seed>130){MEM8(p+0xD)=0;MEM8(p+0x38)=MEM8(p+0x58)=0;MEM64(p+0x98)=(uint64_t)(int64_t)((int)(rnd()%23)-11);
    MEM32(p+0x40)=rnd();MEM32(p+0x60)=rnd();MEM32(p+0x90)=rnd();MEM64(p+0x78)=((uint64_t)rnd()<<32)|rnd();}
  }
  yield_poke=0x12000+(count?rnd()%count:0)*stride+0xD;
  initial=capture(0);memcpy(input,memory,MEMORY_BYTES);
  restore();input_oracle();expected_state=capture(0);unsigned n=events;
  memcpy(expected_memory,memory,MEMORY_BYTES);memcpy(expected_events,log_events,n*sizeof(event));
  restore();helper_calls=0;input_native();state actual=capture(0);
#ifndef RECOMP_PROTOCOL_CHECK
  if(seed==130)assert(helper_calls==2); /* 5000 disabled records, 4096-record batches */
#endif
  if(memcmp(&actual,&expected_state,sizeof actual)||memcmp(memory,expected_memory,MEMORY_BYTES)||events!=n||memcmp(log_events,expected_events,n*sizeof(event))){
   fprintf(stderr,"DIFFERENTIAL FAIL input seed=%u events=%u/%u backedges=%u/%u\n",seed,events,n,g_backedges,expected_state.backedges);return 2;}
  for(unsigned i=0;i<n;++i)if(log_events[i].kind==9)++handovers;++cases;
 }
#ifndef RECOMP_PROTOCOL_CHECK
 assert(untimed_hits>100);
#endif
 uint32_t a=1,b=2,c=3,d=4;
 assert(!void_db_input_untimed(0x80000,0x80000,&a,&b,&c,&d));
 assert(!void_db_input_untimed(UINT32_MAX-10,0x80000,&a,&b,&c,&d));
 assert(!void_db_input_untimed(0x12000,UINT32_MAX-10,&a,&b,&c,&d));
 assert(a==1&&b==2&&c==3&&d==4);
 printf("PASS %u full input aggregation cases, %u hand-overs: all registers, flags, memory, floating results, list mutation and callee/yield snapshots\n",cases,handovers);return 0;
}
'''


class DbInputTest(unittest.TestCase):
    def check(self, protocol=False):
        builder.configure_edition("toe");builder.PGO_USE=True;builder.OUT=ROOT / "build/tests/db-input/prepared"
        path, _ = builder.override_source(ROOT / "generated/game-x86/game_0056.c", True)
        body = function(path.read_text(), "void sub_00494150(void) {")
        oracle = body.replace("sub_00494150(void)", "input_oracle(void)").replace("void_db_input_next(esi, MEM32(eax + 0x24))", "MEM32(esi)")
        oracle = oracle.replace('void_db_input_disabled(esi, esp, &ecx, &edx, &ebp, &edi)', 'MEM8(esi + 0xD)')
        native = body.replace("sub_00494150(void)", "input_native(void)")
        helper = function((ROOT / "android/host/db_native.c").read_text(), "uint32_t void_db_input_next(")
        helper = helper.replace("{", "{++helper_calls;", 1)
        untimed=function((ROOT / "android/host/db_native.c").read_text(), "int void_db_input_untimed(")
        untimed=untimed.replace('    return 1;', '    ++untimed_hits; return 1;')
        disabled=function((ROOT / "android/host/db_native.c").read_text(), "uint32_t void_db_input_disabled(")
        helper=untimed+'\n'+disabled+'\n'+helper
        out=ROOT / "build/tests/db-input" / ("protocol" if protocol else "trace");out.mkdir(parents=True,exist_ok=True)
        (out / "probe.c").write_text(PREFIX + MODEL.replace("/* HELPER */",helper).replace("/* ORACLE */",oracle).replace("/* NATIVE */",native))
        (out / "recomp_types.h").write_text(pc_header((ROOT / "android/runtime/recomp_types.h").read_text()))
        env,linker=environment("x64")
        flags=[CLANG,"/nologo","/W0","/O2","/std:c11","/D_CRT_SECURE_NO_WARNINGS","/DRECOMP_TRACE","/clang:--target=x86_64-pc-windows-msvc","/clang:-fno-strict-aliasing","/clang:-fwrapv","/clang:-ffp-contract=off"]
        if protocol:flags.append("/DRECOMP_PROTOCOL_CHECK")
        command([*flags,"/c","probe.c","/Foprobe.obj"],out,env)
        command([linker,"/nologo","probe.obj","/OUT:probe.exe","/STACK:4194304"],out,env)
        result=command([out / "probe.exe"],out,env,check=False)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr);print(result.stdout.strip())

    def test_exact_input_aggregation(self):
        self.check()

    def test_protocol_observability(self):
        self.check(protocol=True)


if __name__ == "__main__":
    unittest.main()
