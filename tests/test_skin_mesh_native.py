"""Whole indexed mesh plus real packed leaves, versus production guest bodies."""
import hashlib
import json
from pathlib import Path
import sys
import unittest

from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT
import test_skin_native as mesh
import test_skin_math_native as math
from test_scene_native import transformed

HERE=ROOT/'build/relay-gen102/vert1/mesh'


def files(edition,mutant=None,math_mutant=None):
    fact=mesh.MAPS[edition]
    mf=math.CONTRACTS[edition]['functions']
    names='#define SKIN_CANONICAL sub_'+fact['entry']+'\n'
    for entry,stub in zip(fact['calls'],('fallback','resize_scratch','mesh_original_one',
            'mesh_original_two','mesh_original_three','lookup','submit')):
        names+='#define sub_'+entry+' '+stub+'\n'
    oracle=''
    for role,leaf in zip(('one','two','three'),mf):
        oracle+=transformed(edition,'sub_'+leaf['entry'],leaf['unit']).replace(
            'void sub_'+leaf['entry']+'(void)','void mesh_original_'+role+'(void)',1)+'\n'
    oracle+=transformed(edition,'sub_'+fact['entry'],fact['unit']).replace(
        'void sub_'+fact['entry']+'(void)','void skin_oracle(void)',1)
    fixture=mesh.FIXTURE
    begin=fixture.index('/* Keep each opaque transform callback')
    end=fixture.index('#include "actual.h"',begin)
    fixture=fixture[:begin]+'#include "math_actual.h"\n'+fixture[end:]
    fixture=fixture.replace('static unsigned policy,','static unsigned mesh_alias,mesh_no_yield,mesh_batch_calls;\nstatic unsigned policy,')
    fixture=fixture.replace('if(policy&8)MEM32(STACK_VA+12)=VERTICES2;',
        'if(policy&8)MEM32(STACK_VA+12)=VERTICES2;\n'
        '        if(mesh_alias==1)MEM32(SCRATCH_VA)=VERTICES+8;\n'
        '        if(mesh_alias==2)MEM32(STACK_VA+12)=TEMP1-8;\n'
        '        if(mesh_alias==4)MEM32(SCRATCH_VA)=WEIGHT1+16;')
    fixture=fixture.replace('const uint16_t indices[]={0,1,65535,3};',
        'for(unsigned i=4;i<300;i++) {\n'
        ' MEM16(BONES+2*i)=(uint16_t)(i%4);MEM16(INDICES+2*i)=(uint16_t)(i%4);MEM16(INDICES2+2*i)=(uint16_t)(i%4);\n'
        ' MEM32(VERTICES+20*i+8)=random_next();}\n'
        '    const uint16_t indices[]={0,1,65535,3};')
    fixture=fixture.replace('resized_count=count;',
        'for(unsigned i=0;i<256u*24u;i+=4)MEM32(BONES2+i)=random_next();\n'
        '    for(unsigned i=0;i<300;i++){MEM32(VERTICES+20u*i+8)=random_next();MEM32(VERTICES2+20u*i+8)=random_next();}\n'
        '    for(unsigned i=0;i<0x8000;i+=4)MEM32(NORM_TABLE+i)=random_next();\n'
        '    for(unsigned i=0;i<0x800;i+=4)MEM32(WEIGHT_TABLE+i)=random_next();\n'
        '    resized_count=count;')
    fixture=fixture.replace('math_selector_calls!=matrix_calls','0')
    fixture=fixture.replace('g_backedges=seed%4;', 'g_backedges=mesh_alias==3?UINT32_MAX:seed%4;')
    fixture=fixture.replace('MEM32(MESH+0x30)=INDICES;',
        'MEM32(MESH+0x30)=mesh_alias==0?BONES:INDICES;')
    fixture=fixture.replace('MEM16(INDICES+2*i)=indices[i];',
        'MEM16(BONES+2*i)=indices[i];MEM16(INDICES+2*i)=indices[i];')
    fixture=fixture.replace('MEM32(BONE_VECTOR)=BONES;', 'MEM32(BONE_VECTOR)=BONES2;')
    fixture=fixture.replace('recomp_yield_hook=test_yield;',
        'recomp_yield_hook=mesh_no_yield?NULL:test_yield;')
    fixture=fixture.replace('g_st[1]+=.5;',
        'g_mm[5]^=0x1357246813572468ull;g_mm[6]^=0xFFEEDDCCBBAA9988ull;g_st[1]+=.5;')
    fixture=fixture[:fixture.index('int main(int argc,char **argv)')]+r'''
int main(void) {
#ifndef RECOMP_PROTOCOL_CHECK
    policy=yp=mesh_alias=0;setup(901,2,0);recomp_yield_hook=NULL;
    uint32_t guard_sp=STACK_VA-0x24u;
    MEM32(guard_sp+0x44)=INFLUENCES;MEM32(guard_sp+0x48)=BONE_VECTOR;
    MEM32(guard_sp+0x40)=WEIGHT1;MEM32(guard_sp+0x30)=VERTICES;
    MEM32(SCRATCH_VA)=VERTICES+8;
    skin_mesh_regs guard={{2,0,0,guard_sp},MESH+0x30,TEMP1,0,SELF};
    if(void_skin_math_batch(&guard,SCRATCH_VA)) {
        fprintf(stderr,"DIFFERENTIAL FAIL batch admitted an output/normal alias\n");return 1;
    }
#endif
    const int32_t counts[]={-1,0,1,2,3,4,7,17};
    for(unsigned i=0;i<18;i++)for(unsigned n=0;n<8;n++) {
        policy=(i*37)&8;yp=i%3;mesh_alias=i%4;case_number++;
        if(compare(i*0x9E3779B9u+1,counts[n],i%11==0))return 1;
    }
    const int32_t shapes[]={31,64,127,257};
    for(unsigned i=0;i<4;i++) {
        policy=yp=mesh_alias=0;mesh_no_yield=1;case_number++;
        if(compare(87+i,shapes[i],0))return 1;
    }
    policy=yp=0;mesh_alias=4;mesh_no_yield=1;case_number++;
    if(compare(901,17,0))return 1;
#ifndef RECOMP_PROTOCOL_CHECK
    assert(mesh_batch_calls>8);
#endif
    printf("PASS %d integrated meshes, all arities, full memory/GPR/MMX/FP/flags/TRACE/callback/yield\n",case_number);
    return 0;
}
'''
    prefix=mesh.PREFIX.replace('uint16_t g_fpu_cw;',
        'uint16_t g_fpu_cw,g_fpu_sw,g_fpu_tw;unsigned g_fpu_top_bias;uint64_t g_fp_round_mask,g_fp_store_mask;')
    prefix=prefix.replace('int fp_top,fp_cmp,fp_sp;uint16_t fp_cw;',
        'int fp_top,fp_cmp,fp_sp;uint16_t fp_cw,fp_sw,fp_tw;unsigned top_bias;uint64_t round_mask,store_mask;')
    prefix=prefix.replace('s.fp_top=g_fp_top;',
        's.fp_sw=g_fpu_sw;s.fp_tw=g_fpu_tw;s.top_bias=g_fpu_top_bias;'
        's.round_mask=g_fp_round_mask;s.store_mask=g_fp_store_mask;s.fp_top=g_fp_top;')
    fixture=fixture.replace('g_mm[5]^=', 'g_fpu_tw^=0x5A5Au;g_fpu_top_bias^=3u;g_fp_round_mask^=0xA123456789ABCDEFull;g_mm[5]^=')
    fixture=fixture.replace('g_mxcsr=0x3F80;',
        'g_fpu_sw=0x4541;g_fpu_tw=0xA5A5;g_fpu_top_bias=seed%8;'
        'g_fp_round_mask=0x1122334455667788ull;g_fp_store_mask=0xAABBCCDDEEFF1234ull;g_mxcsr=0x3F80;')
    prefix=prefix.replace('if(address>=SCRATCH_VA',
        'if(address>=NORM_TABLE && address<NORM_TABLE+0x8000)address=0x1C0000u+address-NORM_TABLE;\n'
        '    if(address>=WEIGHT_TABLE && address<WEIGHT_TABLE+0x800)address=0x1D0000u+address-WEIGHT_TABLE;\n'
        '    if(address>=SCRATCH_VA')
    defines=f'#define SCRATCH_VA {fact["absolute_reads"][1]}u\n'
    defines+=f'#define NORM_TABLE 0x{mf[0]["normalization_table"]}u\n#define WEIGHT_TABLE 0x{mf[1]["weight_table"]}u\n'
    source=mesh.adapt(mesh.SOURCE.read_text(),edition)
    source=source.replace('if(batched) {','if(batched) {\n        ++mesh_batch_calls;\n'
        '        if(mesh_alias==1||mesh_alias==2||mesh_alias==4){fprintf(stderr,"DIFFERENTIAL FAIL accepted read/write alias\\n");exit(2);}')
    if mutant:source=mutant(source)
    math_source=math.adapt(math.SOURCE.read_text(),edition)
    if math_mutant:math_source=math_mutant(math_source)
    return {'probe.c':defines+prefix+fixture,'actual.h':source,
        'math_actual.h':math_source,'oracle.h':oracle,'names.h':names,
        'native_mode.h':(ROOT/'android/host/native_mode.h').read_text(),
        'skin_math_native.h':(ROOT/'android/host/skin_math_native.h').read_text(),
        'host.h':'#include "recomp_types.h"\n','recomp_types.h':pc_header((ROOT/'android/runtime/recomp_types.h').read_text())}


class SkinMeshNativeTest(unittest.TestCase):
    def check(self,edition,protocol=False,mutant=None,math_mutant=None):
        rejected=bool(mutant or math_mutant)
        out=HERE/(edition+('-protocol' if protocol else '')+('-mutant' if rejected else ''))
        out.mkdir(parents=True,exist_ok=True)
        for name,value in files(edition,mutant,math_mutant).items():(out/name).write_text(value)
        flags=[CLANG,'/nologo','/W0','/O2','/std:c11','/D_CRT_SECURE_NO_WARNINGS',
            '/clang:--target=x86_64-pc-windows-msvc','/clang:-fno-strict-aliasing','/clang:-fwrapv','/clang:-ffp-contract=off']
        if protocol:flags.append('/DRECOMP_PROTOCOL_CHECK')
        env,linker=environment('x64')
        command([*flags,'/c','probe.c','/Foprobe.obj'],out,env)
        command([linker,'/nologo','probe.obj','/OUT:probe.exe','/STACK:1048576'],out,env)
        run=command([out/'probe.exe'],out,env,check=False)
        if rejected:
            self.assertNotEqual(run.returncode,0,run.stdout+run.stderr)
            self.assertIn('DIFFERENTIAL FAIL',run.stderr)
        else:self.assertEqual(run.returncode,0,run.stdout+run.stderr)
        (out/'result.json').write_text(json.dumps(dict(edition=edition,protocol=protocol,
            mutant=rejected,stdout=run.stdout,stderr=run.stderr,
            source_sha256=hashlib.sha256((out/'actual.h').read_bytes()).hexdigest()),indent=2)+'\n')
        print(edition,protocol,run.stdout.strip(),run.stderr[:300],flush=True)

    def test_all_editions(self):
        for edition in mesh.MAPS:
            with self.subTest(edition=edition):self.check(edition)

    def test_protocol(self):self.check('toe',protocol=True)

    def test_reject_stale_mmx_at_yield(self):
        self.check('toe',mutant=lambda s:s.replace('memcpy(g_mm,mesh_mm,sizeof mesh_mm);','((void)0);',1))

    def test_reject_ignored_yield_mmx(self):
        self.check('toe',mutant=lambda s:s.replace('memcpy(mesh_mm,g_mm,sizeof mesh_mm);\n            if(more)',
            '((void)0);\n            if(more)'))

    def test_reject_unchecked_output_alias(self):
        self.check('toe',math_mutant=lambda s:s.replace('!skin_apart(out,bytes,reads[i][0],reads[i][1])','0'))

    def test_reject_missing_weighted_replay(self):
        self.check('toe',math_mutant=lambda s:s.replace('if(i==weighted||i==n-1u)', 'if(i==n-1u)'))

    def test_reject_lost_deeper_frame(self):
        self.check('toe',math_mutant=lambda s:s.replace('for(unsigned k=at;k<13;k++)MEM32',
            'for(unsigned k=5;k<13;k++)MEM32'))


if __name__=='__main__':unittest.main()
