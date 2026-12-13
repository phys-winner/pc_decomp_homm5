"""Run each edition's original lifted writer plus lifted Adler as the oracle."""
import re
import unittest
from test_adler_native import HARNESS as ADLER_HARNESS
from test_static_tls import ROOT, compile_probe
from test_adler_native import TOOLCHAIN

TAIL = r'''
static uint32_t observed_seed[2], observed_buffer[2], observed_length[2], observed_cell[2];
static unsigned calls;
static void observe(uint32_t seed,uint32_t buffer,uint32_t length) {
    assert(calls<2);
    observed_seed[calls]=seed;observed_buffer[calls]=buffer;observed_length[calls]=length;
    observed_cell[calls]=MEM32(MEM32(0x3000+0x30));++calls;
}
#define RECOMP_RETADDR 0xDEAD0000u
#define RECOMP_FLAGS_IN() (_flag_k=g_flag_k,_flag_a=g_flag_a,_flag_b=g_flag_b,_cf=g_flag_cf)
#define RECOMP_ICALL(target) do { \
    assert((target)==0x15001000u); \
    observe(MEM32(esp),MEM32(esp+4),MEM32(esp+8)); \
    PUSH32(esp,RECOMP_RETADDR);RECOMP_FLAGS_OUT();sub_15001000();RECOMP_FLAGS_IN(); \
} while(0)
typedef void (*void_fn)(void);
#include "lifted_adler.h"
#include "lifted_writer.h"
#define h5z_adler32 h5z_adler32_impl
#define h5z_adler_tiny h5z_adler_tiny_impl
#include "kernel.h"
#undef h5z_adler32
#undef h5z_adler_tiny
static uint32_t h5z_adler_tiny(uint32_t seed,const uint8_t *buffer,uint32_t length) {
    observe(seed,buffer?(uint32_t)(buffer-memory):0,length);
    return h5z_adler_tiny_impl(seed,buffer,length);
}
static uint32_t h5z_adler32(uint32_t seed,const uint8_t *buffer,uint32_t length) {
    observe(seed,buffer?(uint32_t)(buffer-memory):0,length);
    return h5z_adler32_impl(seed,buffer,length);
}
static void_fn installed;
static unsigned adds;
static unsigned foreign_calls;
static void foreign_writer(void) { ++foreign_calls; }
static void_fn void_dispatch_find(uint32_t address) { assert(address==WRITER);return lifted_writer; }
static void void_dispatch_add(uint32_t address,void_fn fn) { assert(address==WRITER);installed=fn;++adds; }
#include "native_writer.h"
static uint32_t reg_result[12],live_result[80],trace[8];
static void reset(uint32_t seed,uint32_t tag,uint32_t pointer,uint32_t length,unsigned alias) {
    g_esp=0x1000;g_ecx=0x3000;g_eax=0x456789AB;g_edx=0x23456789;
    g_ebx=0x12345678;g_esi=0x34567890;g_edi=0x56789ABC;g_ebp=0x6789ABCD;
    g_flag_k=FK_NONE;g_flag_a=67;g_flag_b=98;g_flag_cf=1;
    MEM32(IAT)=0x15001000;
    MEM32(0x3030)=alias?0x1004+4*(alias-1):0x4000;
    MEM32(g_esp)=0xCAFEBABE;MEM32(g_esp+4)=tag;MEM32(g_esp+8)=pointer;
    MEM32(g_esp+12)=length;MEM32(g_esp+16)=0xF2345678;
    MEM32(MEM32(0x3030))=seed;calls=0;
}
static void save(uint32_t *r) {
    const uint32_t values[]={g_eax,g_ecx,g_edx,g_esp,g_ebx,g_esi,g_edi,g_ebp,g_flag_k,g_flag_a,g_flag_b,g_flag_cf};
    memcpy(r,values,sizeof values);
}
static void save_live(uint32_t *r) {
    memcpy(r,GPTR(0x1000),20);memcpy(r+5,GPTR(0x3000),0x40);memcpy(r+21,GPTR(0x4000),128);
}
static void compare(uint32_t seed,uint32_t tag,uint32_t pointer,uint32_t length,unsigned alias) {
    reset(seed,tag,pointer,length,alias);lifted_writer();assert(calls==2);
    save(reg_result);save_live(live_result);
    memcpy(trace,observed_seed,8);memcpy(trace+2,observed_buffer,8);
    memcpy(trace+4,observed_length,8);memcpy(trace+6,observed_cell,8);
    reset(seed,tag,pointer,length,alias);installed();assert(calls==2);
    uint32_t result[12],live[80];save(result);save_live(live);
    assert(!memcmp(result,reg_result,sizeof result));
    assert(!memcmp(live,live_result,53*4));
    assert(!memcmp(trace,observed_seed,8) && !memcmp(trace+2,observed_buffer,8));
    assert(!memcmp(trace+4,observed_length,8) && !memcmp(trace+6,observed_cell,8));
    assert(g_esp==0x1014 && MEM32(0x1000)==0xCAFEBABE);
}
int main(void) {
    void_zlib_writer_init();void_zlib_writer_init();assert(adds==1 && installed);
    uint32_t random=0xABCDE123;
    for(unsigned i=0;i<1100000;++i) {random=random*1664525u+1013904223u;memory[0x5000+i]=(uint8_t)(random>>24);}
    const uint32_t lengths[]={0,1,2,4,15,16,17,5551,5552,5553,11104,1048576};
    const uint32_t seeds[]={0,1,0xFFFFFFFF,0xFFF0FFF1,0x12345678};
    for(unsigned s=0;s<sizeof seeds/sizeof *seeds;++s)
        for(unsigned n=0;n<sizeof lengths/sizeof *lengths;++n) {
            compare(seeds[s],0x12340000u+n,0x5000+(n&15),lengths[n],0);
            compare(seeds[s],255,0,lengths[n],0);
        }
    /* A digest update is visible before payload reads, including CRC-cell alias. */
    for(unsigned i=0;i<100;++i) compare(i*1234567u,3,0x4000,4,0);
    compare(0x12345678,255,0x5000,2,1); /* CRC cell aliases marker argument */
    compare(4,17,0x5000,4,3); /* length read must precede first CRC write */
    writer_original=foreign_writer;MEM32(IAT)=0xDEADC0DE;
    installed();assert(foreign_calls==1); /* preserve an unexpected checksum route */
    puts("PASS CRC writer " EDITION ": lifted writer/Adler differential, two-update trace, aliases, full registers/flags, cdecl arguments and ret16");
    return 0;
}
'''


class CrcWriterNativeTest(unittest.TestCase):
    def run_edition(self, edition, address, iat, path):
        source = (ROOT / path).read_text()
        name = f"sub_{address:08X}"
        lifted = re.search(r"void " + name + r"\(void\) \{.*?^}\n", source, re.S | re.M)[0]
        lifted = lifted.replace(name, "lifted_writer")
        adler = (ROOT / "generated/zlib1-x86/zlib1_0000.c").read_text()
        adler = adler[adler.index("void sub_15001000"):adler.index("void sub_15001250")]
        native = (ROOT / "android/host/zlib_writer_native.c").read_text()
        native = native.replace('#include "host.h"', '').replace('#include "zlib_adler_native.h"', '')
        prelude = ADLER_HARNESS[:ADLER_HARNESS.index('static void (*original_adler)')]
        prelude = prelude.replace('memory[1100000]', 'memory[0x1000000]')
        prelude = prelude[:prelude.index('static int void_vm_readable')]
        flags = ["/O2", "/clang:-Wno-unused-variable", "/clang:-Wno-unused-label"]
        definitions = f'#define WRITER 0x{address:X}u\n#define IAT 0x{iat:X}u\n#define EDITION "{edition}"\n'
        definitions += f'#define HOMM5_EDITION "{edition}"\n'
        if edition != "toe":
            definitions += '#define HOMM5_LEGACY_UI\n'
        math = ADLER_HARNESS[ADLER_HARNESS.index('#include <math.h>'):ADLER_HARNESS.index('#include "lifted.h"')]
        compile_probe("crc_writer_" + edition, definitions + prelude + math + TAIL,
                      {"lifted_adler.h": adler, "lifted_writer.h": lifted,
                       "native_writer.h": native,
                       "kernel.h": (ROOT / "android/host/zlib_adler_native.c").read_text()},
                      flags, compiler_override=TOOLCHAIN / "bin/clang-cl.exe")

    def test_toe(self):
        self.run_edition("toe", 0xCAB140, 0xE0A774, "generated/game-x86/game_0676.c")

    def test_vanilla(self):
        self.run_edition("vanilla", 0x4A64D0, 0xDE3768, "generated/vanilla/game-x86/game_0067.c")

    def test_hof(self):
        self.run_edition("hof", 0x8A9A70, 0xDBA768, "generated/hof/game-x86/game_0383.c")


if __name__ == "__main__":
    unittest.main()
