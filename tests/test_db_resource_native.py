"""Resource DB leaves versus freshly transformed ToE bodies, with guest call snapshots."""
import unittest
from unittest.mock import patch
import test_db_native as base

ENTRIES=base.ENTRIES+("00BF67A0","00CF0E30")
NATIVE=base.NATIVE+("void_db_resource_equal","void_db_resource_find")
STUBS=r'''
void sub_00BF69A0(void){
 record(3);if(!MEM8(g_ecx+12)){MEM8(g_ecx+12)=1;MEM32(g_ecx+16)=MEM8(MEM32(g_ecx+20));}
 g_eax=MEM32(g_ecx+16);g_edx^=0x1234;g_ecx^=0x4321;g_esp+=4;
 g_flag_k=FK_TEST;g_flag_a=g_eax;g_flag_b=g_eax;g_flag_cf=0;
}
void sub_00BF6D60(void){record(2);g_eax=MEM32(g_ecx+16);g_ecx^=0x777;g_edx^=0x555;g_esp+=4;}
'''
SETUP=r'''
 if(kind>=5){
  for(unsigned i=0;i<256;++i)MEM8(0x10C4CA0+i)=MEM8(0x1000D48+i);
  g_ecx=obj;MEM32(g_esp+4)=key;
  if(kind==5){
   MEM32(obj+20)=src+300;MEM32(obj+24)=src+300+len;
   MEM32(key)=src;MEM32(key+4)=src+len+(seed%11==0);
   memcpy(GPTR(src+300),GPTR(src),len);
   if(seed%2&&len)MEM8(src+300+len/2)^=1;
  }else{
   unsigned buckets=seed%11?1+rnd()%31:0;
   MEM32(obj+4)=0x11000;MEM32(obj+8)=0x11000+buckets*4;
   MEM32(key+16)=MEM8(src);MEM32(key+20)=src;MEM32(key+24)=src+len;
   MEM8(key+12)=seed%3!=0;
   for(unsigned i=0;i<(buckets?buckets:1);++i)MEM32(0x11000+i*4)=seed%17?0x12000:0;
   for(unsigned i=0;i<5;++i){uint32_t n=0x12000+i*64,t=src+300+i*130;
    MEM32(n)=i==4?0:n+64;MEM32(n+4+16)=MEM8(src);MEM32(n+4+20)=t;MEM32(n+4+24)=t+len;
    MEM8(n+4+12)=seed%3!=0;memcpy(GPTR(t),GPTR(src),len);
    if(i<4&&len)MEM8(t+len/2)^=1;
   }
  }
 }
'''
PROBE=base.PROBE.replace('/* DECLARATIONS */',STUBS+'\n/* DECLARATIONS */')
PROBE=PROBE.replace('initial=capture(0);',SETUP+'\n initial=capture(0);')
PROBE=PROBE.replace('oracle_004C77C0};','oracle_004C77C0,oracle_00BF67A0,oracle_00CF0E30};')
PROBE=PROBE.replace('void_db_fold_find};','void_db_fold_find,void_db_resource_equal,void_db_resource_find};')
PROBE=PROBE.replace('k<5','k<7')

class DbResourceTest(unittest.TestCase):
 def run_probe(self,protocol=False,trace=True):
  with patch.multiple(base,ENTRIES=ENTRIES,NATIVE=NATIVE,PROBE=PROBE):
   base.DbNativeTest().probe(protocol=protocol,trace=trace,directory="db-resource-native")
 def test_pending_routes(self):
  b=base.builder
  extra={b"sub_00BF67A0":b"void_db_resource_equal",b"sub_00CF0E30":b"void_db_resource_find"}
  # The worker delivers this integration as build_android.patch because another
  # worker owns that file. Exercise the exact route table on either side.
  with patch.dict(b.DB_NATIVE_ROUTES,extra):
   calls=b"\n".join(b"void "+n+b"(void) { RECOMP_CALL_P("+n+b", 0x17u, 0x17u, 0, 7); }" for n in extra)
   routed=b.db_native_routes(calls,"toe",module="game")
   for name,router in extra.items():
    self.assertIn(b"void "+name+b"(void) {",routed)
    self.assertIn(b"RECOMP_CALL_P("+router+b",",routed)
   self.assertEqual(b.db_native_routes(calls,"hof",module="game"),calls)
   self.assertEqual(b.db_native_routes(calls,"vanilla",module="game"),calls)
   dispatch=(base.ROOT/"generated/game-x86/recomp_dispatch.c").read_bytes()
   routed=b.db_native_routes(dispatch,"toe",module="game",dispatch=True)
   for name,router in extra.items():self.assertIn(b"{0x"+name[4:]+b"u, "+router+b"}",routed)
 def test_exact_state(self): self.run_probe()
 def test_no_trace(self): self.run_probe(trace=False)
 def test_protocol(self): self.run_probe(protocol=True)

if __name__=='__main__':unittest.main()
