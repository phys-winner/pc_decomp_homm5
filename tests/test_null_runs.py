"""Runs of null references in the saving visitors: the lifted walk against the native one, with the real lifted
archive, stream and reference bodies of each edition (object ids, buffer growth and the CRC are stand-ins)."""
import re
import sys
import unittest

import pefile

from test_mmx_packed import CLANG, command, environment, pc_header
from test_scene_native import transformed
from test_static_tls import ROOT

sys.path.insert(0, str(ROOT / 'tools'))
from editions import generated_root
from port_patches import adapt_host_source

SOURCES = ROOT
OUT = ROOT / 'build/tests/null-runs'
ROLES = ('BASE', 'ADVANCE', 'BEGIN', 'END', 'READING', 'CRC_READING', 'DATA', 'NULL_ID', 'STORE', 'CRC_STORE',
         'CRC_DATA', 'OBJECT', 'OBJECT_FIELD', 'VECTOR', 'TILE', 'TILE_FIELD', 'GRID')
# Function and generated unit per role.
BODIES = {
    'toe': (('0061F290', 173), ('004033B0', 0), ('00825CD0', 333), ('00782CF0', 286), ('00C489B0', 646), ('00412B40', 6),
            ('00C489D0', 646), ('0050BEB0', 97), ('00C48A30', 646), ('00CAB230', 677), ('00CAB140', 676), ('004FA280', 92),
            ('004FA250', 92), ('004FA1A0', 92), ('00C05AC0', 627), ('00C05A90', 627), ('00C059B0', 627)),
    'vanilla': (('0065B5D0', 200), ('00409920', 3), ('00658DE0', 199), ('0048A440', 55), ('00BB9A70', 630), ('00C8AEC0', 682),
                ('00BB9A80', 630), ('00A55DD0', 509), ('00BB9AE0', 630), ('004A65C0', 67), ('004A64D0', 67), ('00459100', 37),
                ('004590D0', 37), ('00459020', 37), ('00A44BE0', 503), ('00A44BB0', 503), ('00A44AD0', 503)),
    'hof': (('004C04D0', 63), ('0044E370', 27), ('009EE680', 487), ('00A49410', 513), ('009EE690', 487), ('00AED7B0', 564),
            ('009EE6A0', 487), ('004DBE60', 76), ('009EE700', 487), ('008A9B60', 383), ('008A9A70', 383), ('0047B340', 42),
            ('0047B310', 42), ('0047B260', 42), ('008078A0', 333), ('00807870', 333), ('00807790', 333)),
}
# The stream's growth, reached by a tail jump; merged into ADVANCE in 1.6.
GROWTH = {'toe': ('008C7450', 383), 'vanilla': None, 'hof': ('009F4870', 489)}
# Vtables of CChunklessSerializer, CWorldCRCSaver and CRMVersionTracker's id base; zlib's crc32 import slot.
TABLES = {'toe': (0xE8D7BC, 0xE93664, 0xE1A534, 0xE0A774), 'vanilla': (0xE5E47C, 0xDF2E0C, 0xDF2A94, 0xDE3768),
          'hof': (0xE1A01C, 0xE0AF9C, 0xDCDB54, 0xDBA768)}
TYPES = ((0, b'.?AVCChunklessSerializer@@'), (0, b'.?AVCWorldCRCSaver@@'), (8, b'.?AVCRMVersionTracker@NWorld@@'))
SLOTS = {0x1C: ('BEGIN', 'BEGIN'), 0x20: ('END', 'END'), 0x28: ('DATA', 'CRC_DATA'), 0x34: ('STORE', 'CRC_STORE'),
         0x3C: ('READING', 'CRC_READING')}

HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
enum { BYTES=0x1100000, LO=0x10000, HI=0x90000, STACK=0x88000, AR=0x10100, OWN=0x10200, ST=0x10400, VEC=0x10500, VB=0x10600,
       OBJ=0x11000, ROWS=0x12000, CELLS=0x14000, BUF=0x30000, OTHER=0xD00000, STREAM_VT=0xD00100, OBJECT_VT=0xD00200, OWNER_VT=0xD00300 };
static uint8_t memory[BYTES+64];
#define VOID_GUEST_BASE ((uintptr_t)memory)
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#define RECOMP_PLAIN_MEMORY
#define RECOMP_X87_WINDOW
#define RECOMP_YIELD_EVERY 64u
#define RECOMP_PROTOCOL_CHECK
#include "recomp_types.h"
uint32_t g_eax,g_ecx,g_edx,g_ebx,g_esp,g_ebp,g_esi,g_edi,g_flag_k,g_flag_a,g_flag_b,g_flag_cf,g_backedges,g_cur_func;
uint32_t g_enter_trace[1024],g_enter_idx;uint64_t g_mm[8];xmm_t g_xmm[8];uint32_t g_mxcsr;
double g_st_win[RECOMP_X87_SLOTS];int64_t g_st_i64_win[RECOMP_X87_SLOTS];int g_fp_sp,g_fp_top,void_fpu_cmp;
uint16_t g_fpu_cw,g_fpu_sw,g_fpu_tw=0xffff;unsigned g_fpu_top_bias;
void (*recomp_yield_hook)(void);
#define FAIL(...) do{fprintf(stderr,"DIFFERENTIAL FAIL " __VA_ARGS__);fputc('\n',stderr);exit(2);}while(0)
void void_lift_trap(uint32_t a,const char*i){FAIL("trap %08X %s",a,i?i:"");}
int void_lift32_span(uintptr_t m,unsigned b,unsigned w,uint32_t p){(void)m;(void)b;(void)w;(void)p;return 1;}
void recomp_protocol_violation(uint32_t s,uint32_t t,uint32_t r){FAIL("protocol %08x %08x %x",s,t,r);}
static const char *void_data_dir(void){return ".";}
static void void_log(const char *format,...){(void)format;}
static unsigned calls,crcs,grows;static uint32_t crc;
static void object_id(void){uint32_t e=g_esp;MEM32(e-4)=0x5C5C0000u|(g_ecx&0xFFFF);MEM32(e-64)^=g_ecx*31u;g_eax=MEM32(g_ecx+0x20);g_ecx=0x77;g_edx=e;g_esp+=4;}
static void other_null(void){g_eax=g_ecx+MEM32(g_esp+4)+7u;g_esp+=8;}
static void grow(void){/* the stream's slot 1 (kept bytes, size): a new block, contents and position kept */
    uint32_t keep=MEM32(g_esp+4),size=MEM32(g_esp+8),s=g_ecx,old=MEM32(s+4),pos=MEM32(s+0x10)-old,block=BUF+0x9000u*(1+grows%6);
    ++grows;if(size>0x8F00||keep>0x8F00)FAIL("growth to %x",size);
    memmove(GPTR(block),GPTR(old),keep);
    MEM32(s+4)=block;MEM32(s+8)=block+size;MEM32(s+0xC)=MEM32(s+0x10)=block+pos;MEM32(g_esp-20)=size;g_eax=1;g_edx=block;g_esp+=12;}
static void crc_stub(void){uint32_t c=MEM32(g_esp+4),p=MEM32(g_esp+8),n=MEM32(g_esp+12);
    while(n--)c=c*16777619u^MEM8(p++);crc=c;++crcs;g_eax=c;g_ecx=p;g_edx=0;g_esp+=4;}
@STUBS@
@BODIES@
recomp_func_t void_resolve(uint32_t a){
    ++calls;
    switch(a){case 1:return object_id;case 2:return grow;case 3:return crc_stub;case 4:return other_null;
@CASES@    }
    FAIL("resolve %08x",a);return 0;
}
#include "vector.h"
#include "grid.h"

static uint32_t seed;static uint32_t rnd(void){seed=seed*1664525u+1013904223u;return seed>>8;}
static const char *const names[]={"serializer","crc","other archive"};
static void setup(uint32_t s,int kind,int grid,int w,int h,int density,int variant){
    static const uint32_t table[3]={CHUNKLESS_VT,CRC_VT,OTHER};
    seed=s;memset(memory+LO,0xCD,HI-LO);grows=crcs=calls=0;crc=0;
    for(int i=0;i<3;i++){@SLOTS@}
    MEM32(CRC_IMPORT)=3;MEM32(TRACKER_VT)=NULL_ID_VA;MEM32(OWNER_VT)=4;
    MEM32(AR)=table[kind];MEM32(AR+0x10)=variant==1?0:OWN;MEM32(AR+0x14)=ST;MEM32(AR+0x18)=2;
    if(kind==1){MEM32(AR+0x10)=0;MEM32(AR+0x30)=MEM32(AR+0x34)=MEM32(AR+0x38)=AR+0x60;MEM32(AR+0x60)=0;MEM8(AR+0x3D)=0;}
    /* owner = tracker + 8; its virtual-base table gives the object base with the deleted flag */
    MEM32(OWN)=variant==5?OWNER_VT:TRACKER_VT;MEM32(OWN+4)=VB;MEM32(VB+4)=0x30;MEM32(OWN+4+0x30+4)=variant==2?0x80000001u:1;MEM8(OWN+8)=0;
    MEM32(OWN+0x60)=MEM32(OWN+0x64)=OBJ;MEM32(OWN-4)=VB+0x40;MEM32(VB+0x44)=0x10;
    MEM32(ST)=STREAM_VT;MEM32(STREAM_VT+4)=2;
    uint32_t capacity=16+rnd()%4000,position=variant==3?rnd()%16:0;
    MEM32(ST+4)=BUF;MEM32(ST+8)=BUF+capacity;MEM32(ST+0x10)=BUF+position;
    MEM32(ST+0xC)=BUF+position+(variant==3?rnd()%(capacity-position):0);MEM32(ST+0x14)=variant==4?0:variant==6?5:4;
    for(uint32_t i=0;i<8;i++){uint32_t o=OBJ+0x40*i;MEM32(o)=OBJECT_VT;MEM32(o+0x20)=i<5?i*1000u:(uint32_t)-7;MEM32(o+4)=VB+0x20;MEM32(o+8)=1;}
    MEM32(VB+0x24)=0;MEM32(OBJECT_VT+0x18)=1;
    for(uint32_t i=0;i<8;i++){uint32_t o=OBJ+0x200+0x40*i;MEM32(o)=0;MEM32(o+4)=VB+0x30;MEM32(o+0x10)=OBJECT_VT;MEM32(o+0x30)=i*77u;}
    MEM32(VB+0x34)=0xC;
    /* rows are apart, in reverse order, with nulls or objects between them */
    int stride=grid?w+(int)(rnd()%4):w;uint32_t between=rnd()%2?0:OBJ;
    for(int i=0;i<stride*h;i++)MEM32(CELLS+4*i)=between;
    for(int y=0;y<h;y++){uint32_t row=CELLS+4u*(uint32_t)(stride*(h-1-y));MEM32(ROWS+4*y)=grid?row:0;
        for(int x=0;x<w;x++)MEM32(row+4*x)=(int)(rnd()%1000)<density?(grid?OBJ+0x200:OBJ)+0x40*(rnd()%8):0;}
    if(grid){MEM32(VEC)=CELLS;MEM32(VEC+4)=ROWS;MEM32(VEC+8)=w;MEM32(VEC+12)=h;}
    else{MEM32(VEC)=CELLS;MEM32(VEC+4)=MEM32(VEC+8)=CELLS+4*w*h;}
    g_eax=s;g_ecx=AR;g_edx=~s;g_ebx=s^0xB;g_esi=s^0x51;g_edi=s^0xD1;g_ebp=s^0xEB;g_esp=STACK;MEM32(STACK)=0x9191;MEM32(STACK+4)=VEC;
    g_flag_k=FK_ADD;g_flag_a=s;g_flag_b=17;g_flag_cf=1;g_fp_sp=64;
}
typedef struct{uint32_t value[14];}state;
static state capture(void){state s={{g_eax,g_ecx,g_edx,g_ebx,g_esp,g_ebp,g_esi,g_edi,g_flag_k,g_flag_a,g_flag_b,g_flag_cf,(uint32_t)g_fp_sp,crc}};return s;}
static uint8_t kept[HI-LO];
static void refused(const char *what,uint32_t archive,int32_t count){
    memcpy(kept,memory+LO,HI-LO);
    if(void_null_run(archive,CELLS,count)||memcmp(kept,memory+LO,HI-LO))FAIL("%s is not left to the element path",what);
}
int main(void){
    static void(*const walk[2][2])(void)={{VECTOR_LIFTED,void_vector_native_visit},{GRID_LIFTED,void_grid_native_visit}};
    static const int densities[]={0,1,10,100,500,1000};
    unsigned cases=0,skipped=0,grown=0;unsigned long long before=0,after=0;
    for(uint32_t s=1;s<=4200;s++){
        int kind=s%3,grid=(s/3)%2,variant=(s/6)%7,density=densities[(s/42)%6];
        seed=s*7919;int w=1+rnd()%60,h=1+rnd()%40;if(s%50<2)w=0;
        setup(s,kind,grid,w,h,density,variant);walk[grid][0]();
        state wanted=capture();memcpy(kept,memory+LO,HI-LO);unsigned growths=grows,sums=crcs,made=calls;
        setup(s,kind,grid,w,h,density,variant);walk[grid][1]();
        state got=capture();
        for(unsigned i=0;i<14;i++)if(wanted.value[i]!=got.value[i])
            FAIL("case %u %s grid%d variant%d density%d %dx%d state%u %08x/%08x",s,names[kind],grid,variant,density,w,h,i,wanted.value[i],got.value[i]);
        for(unsigned i=0;i<HI-LO;i++)if(kept[i]!=memory[LO+i])
            FAIL("case %u %s grid%d variant%d density%d %dx%d memory %05x %02x/%02x",s,names[kind],grid,variant,density,w,h,LO+i,kept[i],memory[LO+i]);
        if(growths!=grows||sums!=crcs)FAIL("case %u growths %u/%u sums %u/%u",s,growths,grows,sums,crcs);
        if(calls>made||(kind==2&&calls!=made))FAIL("case %u calls %u/%u",s,made,calls);
        skipped+=calls<made;grown+=growths;cases++;
        if(density<=1&&kind<2&&(kind==1||variant==0||variant==3)){before+=made;after+=calls;}
    }
    if(before<20*after)FAIL("the runs are not skipped: %llu -> %llu calls",before,after);
    setup(1,0,0,40,20,0,0);
    refused("a negative count",AR,-5);refused("one element",AR,1);
    MEM32(AR+0x18)=1;refused("reading",AR,800);MEM32(AR+0x18)=2;
    MEM32(AR+0x14)=0;refused("no stream",AR,800);MEM32(AR+0x14)=ST;
    MEM32(ST+0x10)=MEM32(ST+8)+4;refused("a position behind the capacity",AR,800);MEM32(ST+0x10)=BUF;
    MEM32(AR)=OTHER;refused("another archive",AR,800);MEM32(AR)=CHUNKLESS_VT;
    if(!void_null_run(AR,CELLS,800))FAIL("a plain run is refused");
    printf("PASS %u cases, %u with skips, %u growths, virtual calls on (nearly) empty arrays %llu -> %llu\n",cases,skipped,grown,before,after);
    return 0;
}
'''


class NullRuns(unittest.TestCase):
    bodies = {}

    def lifted(self, edition):
        if edition not in self.bodies:
            self.bodies[edition] = {role: transformed(edition, 'sub_' + address, f'game_{unit:04d}.c')
                                    for role, (address, unit) in zip(ROLES, BODIES[edition])}
            if GROWTH[edition]:
                address, unit = GROWTH[edition]
                self.bodies[edition]['GROWTH'] = transformed(edition, 'sub_' + address, f'game_{unit:04d}.c')
        return self.bodies[edition]

    def check(self, edition, name='', source=None, header=None):
        address = {role: a for role, (a, _) in zip(ROLES, BODIES[edition])}
        lifted = self.lifted(edition)
        out = OUT / (edition + name)
        out.mkdir(parents=True, exist_ok=True)
        native = {}
        for kind in ('vector', 'grid'):
            path, _ = adapt_host_source(SOURCES / f'android/host/{kind}_native.c', out, edition, SOURCES)
            native[kind] = path.read_text(encoding='utf-8')
        if source:
            changed = {k: source(v) for k, v in native.items()}
            self.assertNotEqual(changed, native)
            native = changed
        runs = (SOURCES / 'android/host/null_runs.h').read_text(encoding='utf-8')
        if header:
            self.assertNotEqual(header(runs), runs)
            runs = header(runs)
        text = ''.join(lifted.values())
        own = set(address.values()) | ({GROWTH[edition][0]} if GROWTH[edition] else set())
        extern = sorted(set(re.findall(r'\bsub_([0-9A-F]{8})\b', text + ''.join(native.values()))) - own)
        stubs = ''.join(f'void sub_{a}(void);\n' for a in sorted(own))
        stubs += ''.join(f'void sub_{a}(void){{FAIL("stub {a}");}}\n' for a in extern)
        text += (f'void void_reference_native_object_dispatch(void){{sub_{address["OBJECT"]}();}}\n'
                 f'void void_reference_native_tile_dispatch(void){{sub_{address["TILE"]}();}}\n')
        slots = ''.join(f'MEM32(table[i]+0x{offset:X})=i==1?0x{address[crc]}:0x{address[chunkless]};'
                        for offset, (chunkless, crc) in SLOTS.items())
        cases = ''.join(f'    case 0x{a}:return sub_{a};\n' for a in sorted(own))
        tables = TABLES[edition]
        names = {'CHUNKLESS_VT': f'0x{tables[0]:X}u', 'CRC_VT': f'0x{tables[1]:X}u', 'TRACKER_VT': f'0x{tables[2]:X}u',
                 'CRC_IMPORT': f'0x{tables[3]:X}u', 'NULL_ID_VA': '0x' + address['NULL_ID'],
                 'VECTOR_LIFTED': 'sub_' + address['VECTOR'], 'GRID_LIFTED': 'sub_' + address['GRID']}
        probe = ''.join(f'#define {k} {v}\n' for k, v in names.items()) + HARNESS
        for key, value in (('STUBS', stubs), ('BODIES', text), ('CASES', cases), ('SLOTS', slots)):
            probe = probe.replace('@' + key + '@', value)
        files = {'probe.c': probe, 'vector.h': native['vector'], 'grid.h': native['grid'], 'null_runs.h': runs,
                 'native_mode.h': (ROOT / 'android/host/native_mode.h').read_text(encoding='utf-8'), 'host.h': '',
                 'recomp_types.h': pc_header((ROOT / 'android/runtime/recomp_types.h').read_text(encoding='utf-8'))}
        for file, content in files.items():
            (out / file).write_text(content, encoding='utf-8')
        env, linker = environment('x64')
        command([CLANG, '/nologo', '/W0', '/O2', '/std:c11', '/D_CRT_SECURE_NO_WARNINGS', '/clang:--target=x86_64-pc-windows-msvc',
                 '/clang:-fno-strict-aliasing', '/clang:-fwrapv', '/clang:-ffp-contract=off', '/c', 'probe.c', '/Foprobe.obj'], out, env)
        command([linker, '/nologo', 'probe.obj', '/OUT:probe.exe'], out, env)
        done = command([out / 'probe.exe'], out, env, check=False)
        if source or header:
            # A run past the end of the array may also crash on the bytes behind it.
            self.assertNotEqual(done.returncode, 0, done.stdout + done.stderr)
            return
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        print(edition + ': ' + done.stdout.strip())

    def test_images(self):
        """The vtables are the named classes, and their slots hold the bodies this test runs."""
        for edition, tables in TABLES.items():
            with self.subTest(edition=edition):
                pe = pefile.PE(str(generated_root(edition) / 'input/H5_Game.exe'), fast_load=True)
                raw = lambda va, size=4: pe.get_data(va - pe.OPTIONAL_HEADER.ImageBase, size)
                word = lambda va: int.from_bytes(raw(va), 'little')
                address = {role: int(a, 16) for role, (a, _) in zip(ROLES, BODIES[edition])}
                for table, (offset, name) in zip(tables, TYPES):
                    locator = word(table - 4)
                    self.assertEqual(word(locator + 4), offset)
                    self.assertEqual(raw(word(locator + 12) + 8, len(name) + 1), name + b'\0')
                for slot, roles in SLOTS.items():
                    for table, role in zip(tables, roles):
                        self.assertEqual(word(table + slot), address[role], (role, hex(slot)))
                self.assertEqual(word(tables[2]), address['NULL_ID'])

    def test_toe(self): self.check('toe')
    def test_vanilla(self): self.check('vanilla')
    def test_hof(self): self.check('hof')

    def mutant(self, name, old, new):
        self.check('toe', '-' + name, header=lambda s: s.replace(old, new))

    def test_reject_wrong_id(self): self.mutant('id', '0xFFFFFFFEu;', '0xFFFFFFFFu;')
    def test_reject_whole_run(self): self.mutant('whole', '    run--;\n', '')
    def test_reject_deleted_owner(self): self.mutant('deleted', '& 0x80u) return 0;', '& 0x80u) {}')
    def test_reject_other_owner(self): self.mutant('owner', ' || MEM32(owner) != NULL_TRACKER', '')
    def test_reject_growth(self): self.mutant('growth', '        if (n > room + 1u) n = room + 1u;\n', '')
    def test_reject_high_water(self): self.mutant('high', '        if (position > MEM32(stream + 0xCu)) MEM32(stream + 0xCu) = position;\n', '')
    def test_reject_reading(self): self.mutant('reading', 'MEM32(archive + 0x18u) == 1u || ', '')

    def test_reject_run_across_rows(self):
        self.check('toe', '-rows', source=lambda s: s.replace('left < in_row ? left : in_row', 'left'))


if __name__ == '__main__':
    unittest.main()
