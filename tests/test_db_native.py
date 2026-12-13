"""DB leaves versus fresh production oracles: all GPRs/flags/memory/call snapshots."""
import re
import sys
import unittest
from pathlib import Path
from test_ai_names_native import HARNESS as NAMES_HARNESS
from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT
from test_d3d_lifecycle import function

sys.path.insert(0, str(ROOT / "tools"))
import build_android as builder

ENTRIES = ("00401B20", "00401C60", "009EAE90", "009EABB0", "004C77C0")
NATIVE = ("void_db_string_range", "void_db_string_copy", "void_db_fold_hash", "void_db_fold_compare", "void_db_fold_find")

PREFIX = NAMES_HARNESS[:NAMES_HARNESS.index("static uint32_t yield_poke;")].replace('#include "names.h"', '')
PROBE = r'''
static uint32_t heap_top,allocation,yield_poke;
static void test_yield(void){record(9);MEM8(yield_poke)^=0x5A;g_flag_k=FK_ADD;g_flag_a=17;g_flag_b=19;g_flag_cf=0;}
void sub_008791F0(void){
 record(1);uint32_t n=MEM32(g_esp+4);g_eax=allocation;heap_top+=n;
 g_ecx=0xC0FE0000u|n;g_edx=allocation^0x01010101u;g_esp+=4;
}
/* DECLARATIONS */
/* ORACLES */
/* FALLBACKS */
/* NATIVE */
static uint8_t input[MEMORY_BYTES],expected_memory[MEMORY_BYTES];
static state initial,expected_state;static event expected_events[MAX_EVENTS];
static void restore(void){
 memcpy(memory,input,MEMORY_BYTES);const state*s=&initial;
 g_eax=s->regs[0];g_ecx=s->regs[1];g_edx=s->regs[2];g_ebx=s->regs[3];g_esp=s->regs[4];g_ebp=s->regs[5];g_esi=s->regs[6];g_edi=s->regs[7];
 g_flag_k=s->flags[0];g_flag_a=s->flags[1];g_flag_b=s->flags[2];g_flag_cf=s->flags[3];
 g_backedges=s->backedges;g_cur_func=s->cur;g_enter_idx=s->trace_index;memcpy(g_enter_trace,s->trace,sizeof s->trace);
 events=heap_top=0;
}
static void setup(unsigned kind,unsigned seed){
 random_state=seed+1;memset(memory,0xCD,MEMORY_BYTES);memset(g_enter_trace,0,sizeof g_enter_trace);
 g_eax=rnd();g_ecx=rnd();g_edx=rnd();g_ebx=rnd();g_esp=0x80000;g_ebp=rnd();g_esi=rnd();g_edi=rnd();
 g_flag_k=FK_CMP;g_flag_a=rnd();g_flag_b=rnd();g_flag_cf=rnd()&1;g_cur_func=99;g_enter_idx=3;
 g_backedges=rnd()%65;recomp_yield_hook=seed%3?NULL:test_yield;
 uint32_t len=rnd()%129;uint32_t src=0x20000,obj=0x10000,key=0x10100;
 allocation=seed%7==0?src+1:seed%7==1?src-1:0x100000;yield_poke=src+len/2;
 for(unsigned i=0;i<256;++i)MEM8(0x1000D48+i)=(uint8_t)(seed%5?((i>='A'&&i<='Z')?i+32:i):rnd());
 for(unsigned i=0;i<1024;++i)MEM8(src+i)=(uint8_t)(seed%4?rnd():rnd()%128);
 MEM32(g_esp)=RECOMP_RETADDR;
 if(kind<2){
  g_ecx=obj;MEM32(key)=src;MEM32(key+4)=src+len;MEM32(key+8)=src+len+1;
  MEM32(g_esp+4)=kind?key:src;MEM32(g_esp+8)=src+len;
  if(kind&&seed%13==0)MEM32(g_esp+4)=obj; /* self-copy: header cleared first */
 }else if(kind==2){g_ecx=key;MEM32(key)=src;MEM32(key+4)=src+len;
  if(seed%17==0){MEM32(key)=g_esp-4;MEM32(key+4)=g_esp;} /* saved ESI aliases source */
 }else if(kind==3){
  MEM32(key)=src;MEM32(obj)=src+300;memcpy(GPTR(src+300),GPTR(src),len);
  if(seed%2&&len)MEM8(src+300+len/2)^=1;
  g_ecx=rnd()%4;g_edx=len;MEM32(g_esp+4)=key;MEM32(g_esp+8)=rnd()%4;MEM32(g_esp+12)=seed%11?len:len+1;MEM32(g_esp+16)=seed%13?obj:key;
  if(seed%19==0){g_edx=0x80000000u;MEM32(g_esp+12)=g_edx;recomp_yield_hook=NULL;}
 }else{
  g_ecx=obj;unsigned buckets=seed%11?1+rnd()%31:0;MEM32(obj+4)=0x11000;MEM32(obj+8)=0x11000+buckets*4;
  MEM32(key)=src;MEM32(key+4)=src+len;MEM32(g_esp+4)=key;
  for(unsigned i=0;i<(buckets?buckets:1);++i)MEM32(0x11000+4*i)=0x12000;
  for(unsigned i=0;i<5;++i){uint32_t n=0x12000+i*16,t=src+300+i*130;
   MEM32(n)=i==4?0:n+16;MEM32(n+4)=t;MEM32(n+8)=t+len;
   memcpy(GPTR(t),GPTR(src),len);if(i<4&&len)MEM8(t+len/2)^=1;
  }
 }
 initial=capture(0);memcpy(input,memory,MEMORY_BYTES);
}
int main(void){
 void(*oracle[])(void)={oracle_00401B20,oracle_00401C60,oracle_009EAE90,oracle_009EABB0,oracle_004C77C0};
 void(*native[])(void)={void_db_string_range,void_db_string_copy,void_db_fold_hash,void_db_fold_compare,void_db_fold_find};
 unsigned cases=0,handovers=0;
 for(unsigned b=0;b<128;++b)for(unsigned lane=0;lane<8;++lane){
  uint64_t word=UINT64_C(0x5B415A407A61605F),want=0;
  word=(word&~(UINT64_C(255)<<(8*lane)))|((uint64_t)b<<(8*lane));
  for(unsigned j=0;j<8;++j){unsigned c=(unsigned)((word>>(8*j))&255);if(c>='A'&&c<='Z')c+=32;want|=(uint64_t)c<<(8*j);}
  if(db_ascii_word(word)!=want){fprintf(stderr,"ASCII lane failure %u %u\n",b,lane);return 3;}
 }
 for(unsigned k=0;k<5;++k)for(unsigned seed=0;seed<256;++seed){
  setup(k,seed);restore();
  lift_trap_catch=1;
  if(setjmp(lift_trap_jmp)){
   uint32_t pc=lift_trap_pc;restore();
   if(!setjmp(lift_trap_jmp)){native[k]();fprintf(stderr,"native missed #DE %08X kind %u seed %u\n",pc,k,seed);return 2;}
   if(lift_trap_pc!=pc){fprintf(stderr,"#DE %08X/%08X kind %u seed %u\n",pc,lift_trap_pc,k,seed);return 2;}
   lift_trap_catch=0;continue;
  }
  oracle[k]();lift_trap_catch=0;
  expected_state=capture(0);unsigned count=events,allocated=heap_top;
  memcpy(expected_memory,memory,MEMORY_BYTES);memcpy(expected_events,log_events,count*sizeof(event));
  restore();native[k]();state actual=capture(0);
  if(memcmp(&actual,&expected_state,sizeof actual)||memcmp(memory,expected_memory,MEMORY_BYTES)||events!=count||heap_top!=allocated||memcmp(log_events,expected_events,count*sizeof(event))){
   fprintf(stderr,"DIFFERENTIAL FAIL kind=%u seed=%u events=%u/%u backedges=%u/%u\n",k,seed,events,count,g_backedges,expected_state.backedges);
   for(unsigned i=0;i<8;++i)if(actual.regs[i]!=expected_state.regs[i])fprintf(stderr,"reg%u %08X/%08X\n",i,actual.regs[i],expected_state.regs[i]);
   for(unsigned i=0;i<MEMORY_BYTES;++i)if(memory[i]!=expected_memory[i]){fprintf(stderr,"memory %08X %02X/%02X\n",i,memory[i],expected_memory[i]);break;}
   return 2;
  }
  for(unsigned i=0;i<count;++i)if(log_events[i].kind==9)++handovers;
  ++cases;
 }
 printf("PASS %u differential cases, %u hand-overs: all registers, flags, full memory, allocation order and callee/yield snapshots\n",cases,handovers);return 0;
}
'''


class DbNativeTest(unittest.TestCase):
    def test_routes_keep_canonical_bodies_and_legacy(self):
        calls = b"\n".join(b"void sub_" + n.encode() + b"(void) { RECOMP_CALL_P(sub_" + n.encode() + b", 0x17u, 0x17u, 0, 7); }" for n in ENTRIES)
        routed = builder.db_native_routes(calls, "toe", module="game")
        for n in ENTRIES:
            self.assertIn(b"void sub_" + n.encode() + b"(void) {", routed)
            self.assertNotIn(b"RECOMP_CALL_P(sub_" + n.encode() + b",", routed)
        self.assertEqual(builder.db_native_routes(calls, "vanilla", module="game"), calls)
        self.assertEqual(builder.db_native_routes(calls, "hof", module="game"), calls)
        self.assertEqual(builder.db_native_routes(calls, "toe", module="host"), calls)
        dispatch = (ROOT / "generated/game-x86/recomp_dispatch.c").read_bytes()
        routed = builder.db_native_routes(dispatch, "toe", module="game", dispatch=True)
        for n, router in zip(ENTRIES, NATIVE):
            self.assertRegex(routed, rb"\{0x" + n.encode() + rb"u, " + router.encode() + rb"\}")
        with self.assertRaises(ValueError):
            builder.db_native_routes(dispatch.replace(b"{0x004C77C0u, sub_004C77C0}", b""), "toe", module="game", dispatch=True)
        self.assertEqual({row["address"] for row in builder.db_native_coverage_entries("toe")},
                         {name.decode()[4:] for name in builder.DB_NATIVE_ROUTES})
        self.assertFalse(builder.db_native_coverage_entries("hof"))

    def production(self, directory="db-native"):
        builder.configure_edition("toe")
        builder.PGO_USE = True
        builder.OUT = ROOT / "build/tests" / directory / "prepared"
        found = {}
        for unit in ("game_0000.c", "game_0073.c", "game_0460.c", "game_0622.c", "game_0698.c"):
            path, _ = builder.override_source(ROOT / "generated/game-x86" / unit, True)
            text = path.read_text()
            for entry in ENTRIES:
                if "void sub_" + entry + "(void) {" in text:
                    body = function(text, "void sub_" + entry + "(void) {")
                    for old, new in builder.DB_NATIVE_ROUTES.items():
                        body = body.replace(new.decode(), old.decode())
                    found[entry] = body
        return "\n".join(found[n] for n in ENTRIES)

    def probe(self, protocol=False, trace=True, directory="db-native"):
        out = ROOT / "build/tests" / directory / ("protocol" if protocol else "trace" if trace else "production")
        out.mkdir(parents=True, exist_ok=True)
        oracle = re.sub(r"sub_(" + "|".join(ENTRIES) + r")\b", r"oracle_\1", self.production(directory=directory))
        declarations = "\n".join("void oracle_" + n + "(void);" for n in ENTRIES)
        fallbacks = "\n".join("void sub_" + n + "(void){oracle_" + n + "();}" for n in ENTRIES)
        native = (ROOT / "android/host/db_native.c").read_text().replace('#include "host.h"', '')
        native = native.replace(function(native, 'void void_db_records_init(void)'), '')
        if len(ENTRIES) == 5:
            native = native[:native.index("/* Resource identifier equality")] + "\n#endif\n"
        fixture = PREFIX + PROBE.replace("/* DECLARATIONS */", declarations).replace("/* ORACLES */", oracle).replace("/* FALLBACKS */", fallbacks).replace("/* NATIVE */", native)
        (out / "probe.c").write_text(fixture)
        (out / "recomp_types.h").write_text(pc_header((ROOT / "android/runtime/recomp_types.h").read_text()))
        env, linker = environment("x64")
        flags = [CLANG, "/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS", "/clang:--target=x86_64-pc-windows-msvc", "/clang:-fno-strict-aliasing", "/clang:-fwrapv", "/clang:-ffp-contract=off"]
        if trace:
            flags.append("/DRECOMP_TRACE")
        if protocol:
            flags.append("/DRECOMP_PROTOCOL_CHECK")
        command([*flags, "/c", "probe.c", "/Foprobe.obj"], out, env)
        command([linker, "/nologo", "probe.obj", "/OUT:probe.exe", "/STACK:4194304"], out, env)
        result = command([out / "probe.exe"], out, env, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        print(result.stdout.strip())

    def test_exact_production_state(self):
        self.probe()

    def test_protocol_publication(self):
        self.probe(protocol=True)

    def test_production_without_trace(self):
        self.probe(trace=False)


if __name__ == "__main__":
    unittest.main()
