"""Input-record initialization versus the fresh production body."""
import unittest
import test_db_native as base
from test_d3d_lifecycle import function
from test_mmx_packed import CLANG, command, environment, pc_header


class DbRecordsTest(unittest.TestCase):
    def check(self, protocol=False):
        b=base.builder;b.configure_edition('toe');b.PGO_USE=True
        out=base.ROOT/'build/tests/db-records'/('protocol' if protocol else 'trace')
        b.OUT=out/'prepared';out.mkdir(parents=True,exist_ok=True)
        p,_=b.override_source(base.ROOT/'generated/game-x86/game_0645.c',True)
        oracle=function(p.read_text(),'void sub_00C44020(void) {').replace('sub_00C44020(void)','oracle_records(void)')
        source=(base.ROOT/'android/host/db_native.c').read_text()
        native=function(source,'void void_db_records_init(void)')
        setup=r'''
 g_ecx=seed%13==0?g_esp-32:seed%17==0?0:obj;
 g_edx=seed%19==0?0xFFFFFFFFu:seed%129;
 yield_poke=g_ecx+4;
'''
        probe=base.PROBE.replace('/* DECLARATIONS */','void sub_00C44020(void);\n'+function(source,'static int db_yields('))
        probe=probe.replace('/* ORACLES */',oracle).replace('/* NATIVE */',native)
        probe=probe.replace('/* FALLBACKS */','void sub_00C44020(void){oracle_records();}')
        probe=probe.replace('initial=capture(0);',setup+'\n initial=capture(0);')
        probe=probe.replace('oracle_00401B20,oracle_00401C60,oracle_009EAE90,oracle_009EABB0,oracle_004C77C0','oracle_records')
        probe=probe.replace('void_db_string_range,void_db_string_copy,void_db_fold_hash,void_db_fold_compare,void_db_fold_find','void_db_records_init')
        probe=probe[:probe.index(' for(unsigned b=0;b<128;')]+probe[probe.index(' for(unsigned k=0;'):]
        probe=probe.replace('k<5','k<1').replace('seed<256','seed<512')
        policy=('#define DB_DIAGNOSTIC_FALLBACK(f) do{f();return;}while(0)\n' if protocol else
                '#define DB_DIAGNOSTIC_FALLBACK(f) ((void)0)\n')
        (out/'probe.c').write_text(base.PREFIX+policy+probe)
        (out/'recomp_types.h').write_text(pc_header((base.ROOT/'android/runtime/recomp_types.h').read_text()))
        env,linker=environment('x64')
        flags=[CLANG,'/nologo','/W0','/O2','/std:c11','/D_CRT_SECURE_NO_WARNINGS','/clang:--target=x86_64-pc-windows-msvc','/clang:-fno-strict-aliasing','/clang:-fwrapv','/DRECOMP_TRACE']
        if protocol:flags.append('/DRECOMP_PROTOCOL_CHECK')
        command([*flags,'/c','probe.c','/Foprobe.obj'],out,env)
        command([linker,'/nologo','probe.obj','/OUT:probe.exe','/STACK:4194304'],out,env)
        r=command([out/'probe.exe'],out,env,check=False)
        self.assertEqual(r.returncode,0,r.stdout+r.stderr);print(r.stdout.strip())

    def test_exact_records(self):self.check()
    def test_protocol(self):self.check(True)


if __name__=='__main__':unittest.main()
