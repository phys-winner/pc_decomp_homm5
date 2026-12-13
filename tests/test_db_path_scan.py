"""Differential B9EA00 scan seam; real EH/body, calls, flags, memory and yields."""
import importlib.util
import unittest
from pathlib import Path
from test_static_tls import ROOT
from test_d3d_lifecycle import function
from test_mmx_packed import CLANG,command,environment,pc_header
import test_db_native as base

STUBS=r'''
uint32_t g_fs_base=0x100;
void sub_0040E860(void){
 record(2);uint32_t dst=MEM32(g_esp+4),start=MEM32(g_esp+8),count=MEM32(g_esp+12);
 uint32_t src=MEM32(g_ecx),len=MEM32(g_ecx+4)-src;
 if(start>len)abort();len-=start;if(count>len)count=len;
 MEM32(dst)=0x30000;MEM32(dst+4)=0x30000+count;MEM32(dst+8)=0x30001+count;
 memcpy(GPTR(0x30000),GPTR(src+start),count);MEM8(0x30000+count)=0;
 g_eax=dst;g_ecx=0xC0;g_edx=0xD0;g_esp+=16;
}
void void_db_string_copy(void){record(3);MEM32(g_ecx)=MEM32(MEM32(g_esp+4));g_eax=g_ecx;g_ecx=0xC1;g_edx=0xD1;g_esp+=8;}
void sub_00879240(void){record(4);g_eax=0xA2;g_ecx=0xC2;g_edx=0xD2;g_esp+=4;}
'''
SETUP=r'''
 g_ecx=obj;g_edx=key;MEM32(key)=src;MEM32(key+4)=src+len;
 if(len&&seed%3==0)MEM8(src)='/';
 for(unsigned i=0;i<len;++i)if(MEM8(src+i)=='#')MEM8(src+i)='!';
 if(len&&seed%4==0)MEM8(src+rnd()%len)='#';
 if(len&&seed%7==0)MEM8(src+len-1)='#';
 if(len&&seed%11==0)MEM8(src)='#';
 MEM32(FS_BASE)=0x1234;
'''

class DbPathScanTest(unittest.TestCase):
 def probe(self,protocol=False):
  b=base.builder;b.configure_edition('toe');b.PGO_USE=True;b.OUT=ROOT/'build/tests/db-path/prepared'
  prepared,_=b.override_source(ROOT/'generated/game-x86/game_0594.c',True)
  body=function(prepared.read_text(),'void sub_00B9EA00(void) {')
  body=body.replace('eax = void_db_path_last(ecx, ecx + eax - 1u); /* 0x00B9EA42: bounded backwards scan */','eax = ecx + eax + (-0x1); /* 0x00B9EA42: lea eax, [ecx + eax - 1] */')
  helper=function((ROOT/'android/host/db_native.c').read_text(),'uint32_t void_db_path_last(uint32_t first, uint32_t last)')
  seam=getattr(b,'db_path_scan_seam',None)
  if seam is None:
   spec=importlib.util.spec_from_file_location('pending_path',ROOT/'build/relay-gen63/p2h/integration.py')
   m=importlib.util.module_from_spec(spec);spec.loader.exec_module(m);seam=m.db_path_scan_seam
  changed=seam((body+'\n').encode(),'toe',module='game').decode()
  oracle=body.replace('sub_00B9EA00(void)','oracle_path(void)')
  changed=changed[changed.index('void sub_00B9EA00(void)'):].replace('sub_00B9EA00(void)','native_path(void)')
  probe=base.PROBE.replace('/* DECLARATIONS */',STUBS+'\n'+helper)
  probe=probe.replace('/* ORACLES */',oracle).replace('/* NATIVE */',changed).replace('/* FALLBACKS */','')
  probe=probe.replace('initial=capture(0);',SETUP+'\n initial=capture(0);')
  probe=probe.replace('oracle_00401B20,oracle_00401C60,oracle_009EAE90,oracle_009EABB0,oracle_004C77C0','oracle_path')
  probe=probe.replace('void_db_string_range,void_db_string_copy,void_db_fold_hash,void_db_fold_compare,void_db_fold_find','native_path')
  probe=probe[:probe.index(' for(unsigned b=0;b<128;')]+probe[probe.index(' for(unsigned k=0;'):]
  probe=probe.replace('k<5','k<1').replace('seed<256','seed<512')
  probe=probe.replace('uint32_t len=rnd()%129;', 'uint32_t len=seed>480?4090+seed%23:rnd()%129;')
  out=ROOT/'build/tests/db-path'/('protocol' if protocol else 'trace');out.mkdir(parents=True,exist_ok=True)
  (out/'probe.c').write_text(base.PREFIX+probe)
  (out/'recomp_types.h').write_text(pc_header((ROOT/'android/runtime/recomp_types.h').read_text()))
  env,linker=environment('x64')
  flags=[CLANG,'/nologo','/W0','/O2','/std:c11','/D_CRT_SECURE_NO_WARNINGS','/clang:--target=x86_64-pc-windows-msvc','/clang:-fno-strict-aliasing','/clang:-fwrapv','/DRECOMP_TRACE']
  if protocol:flags.append('/DRECOMP_PROTOCOL_CHECK')
  command([*flags,'/c','probe.c','/Foprobe.obj'],out,env)
  command([linker,'/nologo','probe.obj','/OUT:probe.exe','/STACK:4194304'],out,env)
  r=command([out/'probe.exe'],out,env,check=False);self.assertEqual(r.returncode,0,r.stdout+r.stderr);print(r.stdout.strip())
 def test_scan_seam(self):self.probe()
 def test_protocol(self):self.probe(protocol=True)

if __name__=='__main__':unittest.main()
