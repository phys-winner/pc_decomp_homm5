"""CRC fusion against the complete original loop, scalar helper and writer."""
import re
import unittest
from test_static_tls import ROOT, compile_probe
from test_adler_native import HARNESS as BASE, TOOLCHAIN

def body(address, edition):
    root = ROOT / 'generated' / ('' if edition == 'toe' else edition) / 'game-x86'
    name = f'sub_{address:08X}'
    for path in root.glob('game_*.c'):
        text = path.read_text()
        start = text.find('void ' + name + '(void) {')
        if start >= 0:
            return text[start:text.index('\n}', start) + 2] + '\n'
    raise AssertionError(name)

HARNESS = r'''
#undef RECOMP_BACKEDGE
static uint32_t g_backedges;
#define RECOMP_BACKEDGE() (++g_backedges)
#define RECOMP_RETADDR 0xDEAD0000u
#define LO8(x) ((uint8_t)(x))
#define SET_LO8(x,v) ((x)=((x)&~255u)|(uint8_t)(v))
#define FK_NARROW(k,s) ((k)|((s)<<8))
#define CMP_EQ(a,b) ((a)==(b))
#define CMP_L(a,b) ((int32_t)(a)<(int32_t)(b))
#define RECOMP_FLAGS_IN() (_flag_k=g_flag_k,_flag_a=g_flag_a,_flag_b=g_flag_b,_cf=g_flag_cf)
typedef void (*void_fn)(void);
static void_fn resolve(uint32_t);
#define RECOMP_CALL(fn) do {PUSH32(esp,RECOMP_RETADDR);RECOMP_FLAGS_OUT();fn();}while(0)
#define RECOMP_ICALL(va) do {void_fn fn=resolve(va);RECOMP_CALL(fn);}while(0)
#define RECOMP_ITAIL(va) do {RECOMP_FLAGS_OUT();resolve(va)();}while(0)
static void abort_resize(void) { abort(); }
static void original_array(void);


static void original_writer(void);
static void original_begin(void);
static void original_end(void);
static void unused_bulk(void) {abort();}
static void original_reading(void);
#include <math.h>
double g_st[8];
int64_t g_st_i64[8];
int g_fp_top, void_fpu_cmp;
uint16_t g_fpu_cw, g_fpu_sw, g_fpu_tw = 0xffff;
unsigned g_fpu_top_bias;
void void_lift_trap(uint32_t address, const char *instruction) { fprintf(stderr, "LIFT TRAP %08X %s\n", address, instruction ? instruction : ""); exit(3); }
int void_lift32_span(uintptr_t memory, unsigned bytes, unsigned write, uint32_t pc) { (void)memory; (void)bytes; (void)write; (void)pc; return 1; }
static inline double fp_ld80(const uint8_t *p) { (void)p; return 0; }
static inline void fp_st80(uint8_t *p, double v) { (void)p; (void)v; }
#include "instruction_math.h"
#include "originals.h"
static void_fn resolve(uint32_t va) {
    if(va==WRITER)return original_writer;
    if(va==BEGIN)return original_begin;
    if(va==END)return original_end;
    if(va==READING)return original_reading;
    if(va==0x15001000)return sub_15001000;
    abort();
}
static int void_vm_writable(uint32_t p,uint32_t n) {return void_vm_readable(p,n);}
static int void_verbose;
static void void_log(const char *text,...) {(void)text;}
static unsigned fallbacks;
static void fallback_array(void) {++fallbacks;original_array();}
#include "kernel.h"
#include "native.h"
static uint32_t source_base=0x8000;
static uint32_t result[12];
static void save(uint32_t *r) {
    const uint32_t values[]={g_eax,g_ecx,g_edx,g_esp,g_ebx,g_esi,g_edi,g_ebp,g_flag_k,g_flag_a,g_flag_b,g_flag_cf};
    memcpy(r,values,sizeof values);
}
static void setup(uint32_t w,uint32_t h,uint32_t seed,int alias,int foreign) {
    g_backedges=0xFFFFFFFEu;
    g_esp=0x2000;g_ecx=0x4000;g_eax=0x23456789;g_edx=0x87654321;
    g_ebx=0x12345678;g_ebp=0x34567890;g_esi=0x567890AB;g_edi=0x67890ABC;
    g_flag_k=FK_NONE;g_flag_a=67;g_flag_b=38;g_flag_cf=1;
    MEM32(g_esp)=0xABCD1234;MEM32(g_esp+4)=0x5000;
    MEM32(0x4000)=foreign?VTABLE+0x100:VTABLE;
    MEM32(0x4030)=alias?0x8000:0x6000;
    MEM32(MEM32(0x4030))=seed;
    MEM32(0x5004)=0x7000;MEM32(0x5008)=w;MEM32(0x500C)=h;
    for(uint32_t y=0;y<h;++y)MEM32(0x7000+4*y)=source_base+2*w*y;
    MEM32(IAT)=0x15001000;
    for(unsigned copy=0;copy<2;++copy){
        uint32_t v=VTABLE+copy*0x100;
        MEM32(v+0x28)=WRITER;MEM32(v+0x1C)=BEGIN;MEM32(v+0x20)=END;MEM32(v+0x3C)=READING;
    }
}
static void compare_current(uint32_t w,uint32_t h,uint32_t seed,int alias,int foreign) {
    setup(w,h,seed,alias,foreign);original_array();save(result);
    uint32_t expected=MEM32(MEM32(0x4030)), expected_backedges=g_backedges;
    setup(w,h,seed,alias,foreign);BULK_DISPATCH();uint32_t actual[12];save(actual);
    if(memcmp(result,actual,sizeof result)) {
        fprintf(stderr,"w=%u h=%u seed=%08X alias=%d foreign=%d\n",w,h,seed,alias,foreign);
        for(unsigned i=0;i<12;++i)fprintf(stderr,"%u %08X %08X\n",i,result[i],actual[i]);abort();
    }
    assert(expected==MEM32(MEM32(0x4030)) && MEM32(0x2000)==0xABCD1234 && MEM32(0x2004)==h);
    assert(g_backedges==expected_backedges && g_backedges==0xFFFFFFFEu);
}
static void compare(uint32_t w,uint32_t h,uint32_t seed,int alias,int foreign) {
    uint32_t random=0x1234;
    for(uint32_t i=0;i<4*w*h+16;++i){random=random*1664525u+1013904223u;memory[source_base+i]=(uint8_t)(random>>24);}
    compare_current(w,h,seed,alias,foreign);
}
int main(void) {
    const uint32_t dims[][2]={{0,0},{0,5},{1,1},{2,3},{17,31},{128,129},{177,177},{256,256},
        {1023,1},{1024,1},{1025,1},{4095,1},{4096,1},{4097,1},
        {32768,1},{32769,1},{32768,4},{43691,3}};
    const uint32_t seeds[]={0,1,0xFFFFFFFF,0xFFF1FFF1,0x12345678};
    for(unsigned i=0;i<sizeof dims/sizeof *dims;++i)
        for(unsigned s=0;s<sizeof seeds/sizeof *seeds;++s)compare(dims[i][0],dims[i][1],seeds[s],0,0);
    assert(!fallbacks);
    compare(9,7,0x12345678,1,0);assert(fallbacks==1); /* CRC overlaps source: keep each intermediate store. */
    compare(7,9,1,0,1);assert(fallbacks==2); /* foreign stream retains original calls */
    compare(177,177,1,0,0);
    for(unsigned s=0;s<sizeof seeds/sizeof *seeds;++s)compare_current(177,177,seeds[s],0,0);
    compare_current(177,177,1,0,0);uint32_t old=MEM32(0x6000);
    memory[source_base+177u*177u*STRIDE-1u]^=1;
    compare_current(177,177,1,0,0);
    assert(MEM32(0x6000)!=old);
    memcpy(GPTR(0x800000),GPTR(source_base),177u*177u*STRIDE);
    source_base=0x800000;compare_current(177,177,0xFFFFFFFF,0,0);
    compare_current(177,176,1,0,0);
    compare(1,1,1,0,0);compare_current(1,1,1,0,0);
    source_base=0x8000;compare(43691,3,1,0,0);compare_current(43691,3,1,0,0);
    assert(fallbacks==2);
    puts("PASS terrain CRC " EDITION ": lifted differential, live seeds, last-byte mutation, relocated equal content, changed length, GPR/flags/ESP/counter, alias/foreign fallback");
}
'''


class TerrainBulkTest(unittest.TestCase):
    def run_edition(self, edition, byte, word, writer, begin, end, reading, vtable, iat):
        for entry,stride in [(byte,1),(word,4)]:
            with self.subTest(stride=stride):
                array=body(entry,edition)
                targets=re.findall(r'RECOMP_CALL\((sub_[0-9A-F]{8})\)',array)
                originals=array+body(writer,edition)+body(begin,edition)+body(end,edition)+body(reading,edition)
                names={f'sub_{entry:08X}':'original_array',f'sub_{writer:08X}':'original_writer',
                    f'sub_{begin:08X}':'original_begin',f'sub_{end:08X}':'original_end',f'sub_{reading:08X}':'original_reading'}
                names.update({n:'abort_resize' for n in targets})
                for a,b in names.items():originals=originals.replace(a,b)
                adler=(ROOT/'generated/zlib1-x86/zlib1_0000.c').read_text()
                # The existing native Adler dispatch has no guest backedges.
                adler_body=adler[adler.index('void sub_15001000'):adler.index('void sub_15001250')]
                originals=adler_body.replace('RECOMP_BACKEDGE();','(void)0;')+originals
                native=(ROOT/'android/host/zlib_terrain_bulk_native.c').read_text().replace('#include "host.h"','')
                native=native.replace(f'sub_{entry:08X}','fallback_array').replace(f'sub_{word if stride==1 else byte:08X}','unused_bulk')
                prelude=BASE[:BASE.index('static void (*original_adler)')].replace('memory[1100000]','memory[0x1000000]')
                definitions='\n'.join(f'#define {k} 0x{v:X}u' for k,v in dict(WRITER=writer,BEGIN=begin,END=end,READING=reading,VTABLE=vtable,IAT=iat).items())
                definitions+=f'\n#define EDITION "{edition}"\n#define TERRAIN_CRC_EDITION {("toe","vanilla","hof").index(edition)}\n'
                definitions+=f'#define STRIDE {stride}u\n'
                definitions+='#define BULK_DISPATCH void_terrain_'+('byte' if stride==1 else 'word')+'_crc_dispatch\n'
                if edition!='toe':definitions+='#define HOMM5_LEGACY_UI\n'
                compile_probe(f'terrain_bulk_{edition}_{stride}',definitions+prelude+HARNESS,
                    {'originals.h':originals,'native.h':native,'kernel.h':(ROOT/'android/host/zlib_adler_native.c').read_text()},
                    ['/O2','/clang:-Wno-unused-function','/clang:-Wno-unused-variable','/clang:-Wno-unused-label','/clang:-Wno-self-assign'],
                    compiler_override=TOOLCHAIN/'bin/clang-cl.exe')
    def test_toe(self):self.run_edition('toe',0x4FAC50,0x4FACF0,0xCAB140,0x825CD0,0x782CF0,0x412B40,0xE93664,0xE0A774)
    def test_hof(self):self.run_edition('hof',0x4E24A0,0x4E2540,0x8A9A70,0x9EE680,0xA49410,0xAED7B0,0xE0AF9C,0xDBA768)
    def test_vanilla(self):self.run_edition('vanilla',0x4AED80,0x411CB0,0x4A64D0,0x658DE0,0x48A440,0xC8AEC0,0xDF2E0C,0xDE3768)
if __name__=='__main__':unittest.main()
