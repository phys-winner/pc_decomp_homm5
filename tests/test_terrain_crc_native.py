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
#define RECOMP_YIELD_EVERY 0x10000u
static uint32_t g_backedges, initial_backedges;
static unsigned g_mach_waiters=1;
#if defined(RECOMP_YIELD_ON_WAITERS)
#define COUNT_BACKEDGE g_mach_waiters
#else
#define COUNT_BACKEDGE 1
#endif
static unsigned yields;
static uint32_t hook_state[13], hook_crc;
static void record_yield(void);
static void (*recomp_yield_hook)(void);
#define RECOMP_BACKEDGE() do { if (COUNT_BACKEDGE && ++g_backedges >= RECOMP_YIELD_EVERY && recomp_yield_hook) { \
    g_backedges=0; RECOMP_FLAGS_OUT(); recomp_yield_hook(); RECOMP_FLAGS_IN(); } } while (0)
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
static void original_element(void);
static void original_scalar(void);
static void original_writer(void);
static void original_begin(void);
static void original_end(void);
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
static int repeat_rows;
static void fallback_array(void) {++fallbacks;original_array();}
#include "kernel.h"
#include "native.h"
static uint32_t result[13];
static void save(uint32_t *r) {
    const uint32_t values[]={g_eax,g_ecx,g_edx,g_esp,g_ebx,g_esi,g_edi,g_ebp,g_flag_k,g_flag_a,g_flag_b,g_flag_cf,g_backedges};
    memcpy(r,values,sizeof values);
}
static int native_call, mutate_inputs;
static uint32_t hook_rearm;
static void record_yield(void) {
    ++yields;save(hook_state);hook_crc=MEM32(MEM32(0x4030));
    if(native_call && mutate_inputs) {
        /* A competing guest can change inputs after publication. No reread,
         * validation or restoration of these bytes is allowed afterwards. */
        MEM32(0x5008)=0xDEADBEEF;MEM32(0x7000)=0;MEM32(0x8000)=0;
    }
    if(hook_rearm)g_backedges=hook_rearm;
}
static void setup(uint32_t w,uint32_t h,uint32_t seed,int alias,int foreign) {
    g_backedges=initial_backedges;yields=0;
    g_esp=0x2000;g_ecx=0x4000;g_eax=0x23456789;g_edx=0x87654321;
    g_ebx=0x12345678;g_ebp=0x34567890;g_esi=0x567890AB;g_edi=0x67890ABC;
    g_flag_k=FK_NONE;g_flag_a=67;g_flag_b=38;g_flag_cf=1;
    MEM32(g_esp)=0xABCD1234;MEM32(g_esp+4)=0x5000;
    MEM32(0x4000)=foreign?VTABLE+0x100:VTABLE;
    MEM32(0x4030)=alias?0x8000:0x6000;
    MEM32(MEM32(0x4030))=seed;
    MEM32(0x5004)=0x7000;MEM32(0x5008)=w;MEM32(0x500C)=h;
    for(uint32_t y=0;y<h;++y)MEM32(0x7000+4*y)=0x8000+(repeat_rows?0:2*w*y);
    MEM32(IAT)=0x15001000;
    for(unsigned copy=0;copy<2;++copy){
        uint32_t v=VTABLE+copy*0x100;
        MEM32(v+0x28)=WRITER;MEM32(v+0x1C)=BEGIN;MEM32(v+0x20)=END;MEM32(v+0x3C)=READING;
    }
}
static void compare(uint32_t w,uint32_t h,uint32_t seed,int alias,int foreign) {
    uint32_t random=0x1234;
    for(uint32_t i=0;i<2*w*h+16;++i){random=random*1664525u+1013904223u;memory[0x8000+i]=(uint8_t)(random>>24);}
    setup(w,h,seed,alias,foreign);native_call=0;original_array();save(result);
    unsigned expected_yields=yields;
    uint32_t expected=MEM32(MEM32(0x4030));
    setup(w,h,seed,alias,foreign);native_call=1;void_terrain_crc_dispatch();uint32_t actual[13];save(actual);
    assert(!memcmp(result,actual,sizeof result));
    assert(expected==MEM32(MEM32(0x4030)) && MEM32(0x2000)==0xABCD1234 && MEM32(0x2004)==0x5000);
    if(!alias && !foreign) {
        assert(yields==(expected_yields!=0));
        if(yields) {
            assert(!memcmp(hook_state,actual,sizeof actual) && hook_crc==expected);
            if(mutate_inputs)assert(MEM32(0x5008)==0xDEADBEEF && !MEM32(0x7000) && !MEM32(0x8000));
        }
    } else assert(yields==expected_yields);
}
int main(void) {
    const uint32_t dims[][2]={{0,0},{0,5},{1,1},{2,3},{17,31},{128,129},{256,256},{257,513}};
    const uint32_t seeds[]={0,1,0xFFFFFFFF,0xFFF1FFF1,0x12345678};
    for(unsigned i=0;i<sizeof dims/sizeof *dims;++i)
        for(unsigned s=0;s<sizeof seeds/sizeof *seeds;++s)compare(dims[i][0],dims[i][1],seeds[s],0,0);
    assert(!fallbacks);
    const uint32_t counters[]={0,65534,65535,65536,0xFFFFFFFEu,0xFFFFFFFFu};
    for(unsigned hook=0;hook<2;++hook) {
        recomp_yield_hook=hook?record_yield:NULL;
        for(unsigned b=0;b<sizeof counters/sizeof *counters;++b) {
            initial_backedges=counters[b];
            for(unsigned i=0;i<sizeof dims/sizeof *dims;++i)
                compare(dims[i][0],dims[i][1],1,0,0);
        }
    }
    mutate_inputs=1;initial_backedges=65535;compare(257,513,1,0,0);mutate_inputs=0;
    repeat_rows=1;compare(177,177,0xFFFFFFFF,0,0);repeat_rows=0;
#if defined(RECOMP_YIELD_ON_WAITERS)
    g_mach_waiters=0;initial_backedges=65535;compare(257,513,1,0,0);
    assert(!yields && g_backedges==initial_backedges);
    g_mach_waiters=1;
#endif
    assert(!fallbacks); /* Crossing even multiple quanta must remain fused. */
    compare(9,7,0x12345678,1,0);assert(fallbacks==1); /* CRC overlaps source: keep each intermediate store. */
    compare(7,9,1,0,1);assert(fallbacks==2); /* foreign stream retains original calls */
    initial_backedges=65535;setup(2,3,1,0,0);hook_rearm=123;
    void_terrain_crc_dispatch();assert(yields==1 && g_backedges==123); /* lock-stress may rearm in the hook. */
    puts("PASS terrain CRC " EDITION ": lifted differential, repeated row pointers, waiter gating, GPR/flags/ESP/backedges, wrap/multiple boundaries, published-state handoff, mutation/alias fallback");
}
'''

class TerrainCrcTest(unittest.TestCase):
    def run_edition(self, edition, entry, writer, begin, end, reading, vtable, iat):
        array = body(entry, edition)
        targets = re.findall(r'RECOMP_CALL\((sub_[0-9A-F]{8})\)', array)
        self.assertEqual(len(targets), 3)
        element = body(int(targets[2][4:], 16), edition)
        scalar_target = re.findall(r'RECOMP_CALL\((sub_[0-9A-F]{8})\)', element)[0]
        scalar = body(int(scalar_target[4:], 16), edition)
        originals = array + element + scalar + body(writer, edition) + body(begin, edition) + body(end, edition) + body(reading, edition)
        names = {f'sub_{entry:08X}': 'original_array', targets[0]: 'abort_resize', targets[1]: 'abort_resize',
                 targets[2]: 'original_element', scalar_target:'original_scalar',
                 f'sub_{writer:08X}':'original_writer',f'sub_{begin:08X}':'original_begin',
                 f'sub_{end:08X}':'original_end',f'sub_{reading:08X}':'original_reading'}
        for before, after in names.items():
            originals = originals.replace(before, after)
        adler = (ROOT / 'generated/zlib1-x86/zlib1_0000.c').read_text()
        # Adler is already a native dispatch replacement in this leg; its
        # lifted internal loops are not serializer backedges in production.
        adler_body = adler[adler.index('void sub_15001000'):adler.index('void sub_15001250')]
        originals = adler_body.replace('RECOMP_BACKEDGE();', '(void)0;') + originals
        native = (ROOT / 'android/host/zlib_terrain_native.c').read_text().replace('#include "host.h"','')
        native = native.replace(f'sub_{entry:08X}', 'fallback_array')
        prelude = BASE[:BASE.index('static void (*original_adler)')].replace('memory[1100000]','memory[0x1000000]')
        definitions = '\n'.join(f'#define {k} 0x{v:X}u' for k,v in dict(WRITER=writer,BEGIN=begin,END=end,READING=reading,VTABLE=vtable,IAT=iat).items())
        definitions += f'\n#define EDITION "{edition}"\n#define TERRAIN_CRC_EDITION {0 if edition=="toe" else 2}\n'
        if edition != 'toe': definitions += '#define HOMM5_LEGACY_UI\n'
        for waiters in (False, True):
            with self.subTest(waiters=waiters):
                compile_probe('terrain_crc_'+edition+('_waiters' if waiters else ''), definitions + prelude + HARNESS,
                              {'originals.h':originals,'native.h':native,
                               'kernel.h':(ROOT/'android/host/zlib_adler_native.c').read_text()},
                              ['/O2','/clang:-Wno-unused-variable','/clang:-Wno-unused-label','/clang:-Wno-self-assign',
                               *(['/DRECOMP_YIELD_ON_WAITERS'] if waiters else [])],
                              compiler_override=TOOLCHAIN/'bin/clang-cl.exe')

    def test_toe(self):
        self.run_edition('toe',0x4FAD90,0xCAB140,0x825CD0,0x782CF0,0x412B40,0xE93664,0xE0A774)

    def test_hof(self):
        self.run_edition('hof',0x4E25E0,0x8A9A70,0x9EE680,0xA49410,0xAED7B0,0xE0AF9C,0xDBA768)

if __name__ == '__main__':unittest.main()
