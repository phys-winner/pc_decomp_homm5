"""Run the production archive fallback against the real texconv/ASTC decoder."""
from pathlib import Path
import sys
import tempfile
import unittest

from test_static_tls import ROOT, compile_probe
from test_texconv import build_probe

sys.path.insert(0, str(ROOT / "tools"))
from port_patches import adapt_host_source, load_contract


HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <setjmp.h>
#include "texconv.h"
#define __ANDROID__ 1
typedef long long off_t;
typedef long long ssize_t;
static uint8_t memory[0x80000],archive[0x10000],before[0x10000],input_dds[0x10000];
static uint32_t g_ecx,g_eax,g_esp,archive_size,dds_size,output_size;
#define GPTR(a) (memory+(uint32_t)(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define FOURCC TEXCONV_FOURCC
#define ARG(n) MEM32(g_esp+4+4*(n))
typedef struct {uint32_t fourcc;} d3d_native_format;
static d3d_native_format formats[]={{TEXCONV_ASTC_4x4},{TEXCONV_ASTC_5x5},{TEXCONV_ASTC_6x6},{TEXCONV_ETC2_RGB},{TEXCONV_ETC2_RGBA}};
static int supported,mod_cache,mod_hit,fail_mode,allocs,frees,owned,destroyed,original_calls,reads,decode_calls;
static int read_eintr,read_short;
static jmp_buf fatal_jump;
static int void_vm_readable(uint32_t a,uint32_t n) {return a>=0x100&&(uint64_t)a+n<=sizeof memory;}
static uint32_t void_galloc(uint32_t n) {if(fail_mode==1)return 0;assert(!owned&&n<0x20000);owned=1;allocs++;memset(GPTR(0x10000),0xCD,n);return 0x10000;}
static void void_gfree(uint32_t a) {assert(a==0x10000&&owned);owned=0;frees++;}
static void void_log(const char *s,...) {(void)s;}
static void void_fatal(const char *s,...) {(void)s;longjmp(fatal_jump,1);}
static const d3d_native_format *d3d_native_find(uint32_t f) {for(unsigned i=0;i<5;i++)if(formats[i].fourcc==f)return &formats[i];return NULL;}
static int d3d_native_supported(const d3d_native_format *n) {return n&&(supported||n->fourcc==TEXCONV_ETC2_RGB||n->fourcc==TEXCONV_ETC2_RGBA);}
static int void_file_host_fd(uint32_t handle) {assert(handle==0x1234);return 7;}
static ssize_t pread(int fd,void *out,uint32_t n,off_t offset) {
    assert(fd==7&&offset>=0);reads++;
    if(read_eintr){read_eintr=0;errno=EINTR;return -1;}
    if(fail_mode==4&&reads>2)return -1;
    if((uint64_t)offset+n>archive_size)return 0;
    if(read_short&&n>7)n=7;
    memcpy(out,archive+(size_t)offset,n);return n;
}
static int void_file_has_mod_textures(uint32_t h) {assert(h==0x1234);return mod_cache;}
static uint8_t *void_file_mod_texture(uint32_t h,uint32_t off,uint32_t crc,uint32_t n) {
    assert(h==0x1234&&off==0x200&&crc==0x12345678&&n==dds_size);
    if(!mod_hit)return NULL;uint8_t *p=(uint8_t *)malloc(n);assert(p);memcpy(p,input_dds,n);return p;
}
static void sub_0047BC70(void) {assert(g_ecx==0x5000);original_calls++;g_eax=0x7777;g_esp+=8;}
static uint32_t void_call_guest(uint32_t va,int n,const uint32_t *args,int pops) {
    assert(va==0x00878FD0&&n==1&&*args==0x18&&!pops);return fail_mode==2?0:0x6000;
}
static uint32_t void_call_guest_this(uint32_t va,uint32_t stream,int n,const uint32_t *args) {
    assert(stream==0x6000);g_ecx=stream;
    if(va==0x004034D0)assert(!n&&!args);
    else if(va==0x008C7610){assert(n==1);output_size=*args;MEM32(stream+4)=fail_mode==3?0:0x40000;}
    else {assert(va==0x00403500&&n==1&&*args==1);destroyed++;}
    return stream;
}
static int decode(const uint8_t *p,uint64_t n,uint32_t face,uint32_t level,uint8_t *out) {
    decode_calls++;if(fail_mode==5)return -1;return texconv_decode_converted_face(p,n,face,level,out);
}
#define RTLD_NOW 2
#define RTLD_LOCAL 0
static void *dlopen(const char *name,int flags) {assert(!strcmp(name,"libtexconv.so"));(void)flags;return fail_mode==6?NULL:(void *)1;}
static void *dlsym(void *lib,const char *name) {
    assert(lib==(void *)1);
    if(!strcmp(name,"texconv_decode_converted_face"))return (void *)decode;
    assert(!strcmp(name,"texconv_decode_dxt"));return (void *)texconv_decode_dxt;
}
static void sub_00A9CDC0_lifted(void) {g_eax=6;g_esp+=4;}
static void sub_00CC5F50_lifted(void) {assert(0);}
void void_shadow_texture_loaded(void) {}
static void *source_malloc(size_t n) {return fail_mode==7?NULL:malloc(n);}
#define malloc source_malloc
/* PRODUCTION */
#undef malloc
static void put32(uint8_t *p,unsigned at,uint32_t v) {memcpy(p+at,&v,4);}
static uint32_t get32(const uint8_t *p,unsigned at) {uint32_t v;memcpy(&v,p+at,4);return v;}
static unsigned width(unsigned level) {unsigned w=13u>>level;return w?w:1;}
static unsigned height(unsigned level) {unsigned h=9u>>level;return h?h:1;}
static void fixture(unsigned block,unsigned faces,int original_exists) {
    memset(memory,0,sizeof memory);memset(archive,0,sizeof archive);memset(input_dds,0,sizeof input_dds);
    g_ecx=0x5000;g_esp=0x3000;MEM32(0x5018)=0x1234;MEM32(0x500c)=0x5100;
    ARG(0)=2;MEM32(0x5108)=0x5200;MEM32(0x5210)=0x12345678;MEM32(0x522a)=0x200;
    put32(input_dds,0,FOURCC('D','D','S',' '));put32(input_dds,4,124);put32(input_dds,8,0xa1007);
    put32(input_dds,12,9);put32(input_dds,16,13);put32(input_dds,28,4);
    put32(input_dds,36,TEXCONV_MARKER);put32(input_dds,40,2);put32(input_dds,44,FOURCC('D','X','T','5'));put32(input_dds,48,4);
    put32(input_dds,76,32);put32(input_dds,80,4);put32(input_dds,84,FOURCC('H','5','A','0'+block));
    put32(input_dds,108,0x401008);put32(input_dds,112,faces==6?0xfe00:0);
    unsigned at=128;
    for(unsigned face=0;face<faces;face++)for(unsigned l=0;l<4;l++) {
        unsigned w=width(l),h=height(l),native=((w+block-1)/block)*((h+block-1)/block);
        unsigned slot=((w+3)/4)*((h+3)/4)*16;
        assert(native*16<=slot);
        for(unsigned b=0;b<native;b++) {
            uint8_t *p=input_dds+at+b*16;
            /* ASTC LDR void-extent block, exact 8-bit channel values. */
            p[0]=0xfc;p[1]=0xfd;memset(p+2,0xff,6);
            p[8]=p[9]=(uint8_t)(17+face*16+l*8);p[10]=p[11]=68;
            p[12]=p[13]=136;p[14]=p[15]=255;
        }
        at+=slot;
    }
    dds_size=at;MEM32(0x5218)=at;
    /* A different unselected original can coexist without changing the winner. */
    if(original_exists)memset(archive+64,0x42,128);
    memcpy(archive+0x200,"PK\003\004",4);archive[0x200+26]=11;archive[0x200+28]=5;
    memcpy(archive+0x200+46,input_dds,at);archive_size=0x200+46+at;
    memcpy(before,archive,archive_size);
    supported=mod_cache=mod_hit=fail_mode=read_eintr=read_short=reads=decode_calls=destroyed=original_calls=0;
    assert(!owned&&allocs==frees);
}
static void run(void) {
    void_open_mod_texture();assert(g_esp==0x3008&&!memcmp(archive,before,archive_size));
    assert(!owned&&allocs==frees);
}
static void image(unsigned faces) {
    assert(g_eax==0x6000&&!original_calls);
    const uint8_t *p=GPTR(0x40000);assert(get32(p,80)==0x41&&!get32(p,84)&&get32(p,88)==32);
    assert(get32(p,12)==9&&get32(p,16)==13&&get32(p,28)==4&&get32(p,20)==52);
    assert(!get32(p,36)&&get32(p,112)==(faces==6?0xfe00u:0u));
    unsigned at=128;
    for(unsigned face=0;face<faces;face++)for(unsigned l=0;l<4;l++) {
        /* Covers skipping any whole prefix of levels, including the tiny tail. */
        for(unsigned i=0;i<width(l)*height(l);i++,at+=4) {
            assert(p[at]==136&&p[at+1]==68&&p[at+2]==17+face*16+l*8&&p[at+3]==255);
        }
    }
    assert(at==output_size);
    /* Actual old path: these same ASTC bytes decoded as DXT5 fail image equality. */
    uint8_t wrong[13*9*4];assert(!texconv_decode_dxt(FOURCC('D','X','T','5'),input_dds+128,13,9,wrong));
    assert(wrong[0]!=17||wrong[1]!=68||wrong[2]!=136||wrong[3]!=255);
    g_ecx=0x40004;g_esp=0x3000;sub_00A9CDC0();assert(g_eax==6&&g_esp==0x3004);
    const d3d_native_format *out=NULL;assert(!d3d_native_take(13,9,FOURCC('D','X','T','5'),&out));
}
int main(void) {
    /* Missing library must fail on the first attempt, before the cached dlsym. */
    fixture(4,1,0);fail_mode=6;run();assert(!g_eax&&!original_calls&&!decode_calls);
    for(unsigned block=4;block<=6;block++)for(unsigned faces=1;faces<=6;faces+=5)for(int originals=0;originals<2;originals++) {
        fixture(block,faces,originals);run();image(faces);assert(decode_calls==(int)faces*4);
        fixture(block,faces,originals);supported=1;run();assert(g_eax==0x7777&&original_calls==1&&!decode_calls&&!reads);
        memcpy(GPTR(0x8000),input_dds,dds_size);g_ecx=0x8004;g_esp=0x3000;sub_00A9CDC0();assert(g_eax==5);
        const d3d_native_format *out=NULL;
        assert(d3d_native_take(6,4,FOURCC('D','X','T','5'),&out)&&out->fourcc==get32(input_dds,84));
        assert(!d3d_native_take(6,4,FOURCC('D','X','T','5'),&out));
        /* An ordinary header must invalidate a pending converted texture. */
        g_ecx=0x8004;sub_00A9CDC0();MEM32(0x8024)=0;sub_00A9CDC0();
        assert(!d3d_native_take(13,9,FOURCC('D','X','T','5'),&out));
    }
    for(int failure=1;failure<=7;failure++) {
        fixture(5,6,0);fail_mode=failure;if(failure==6)continue;
        run();assert(!g_eax&&!original_calls);assert(destroyed==(failure==3));
    }
    fixture(6,6,0);read_eintr=read_short=1;run();image(6);
    /* Unsupported mod cache is refused and its original selected entry opens. */
    fixture(4,1,1);mod_cache=mod_hit=1;memset(archive+0x200+46+36,0,4);
    put32(archive+0x200+46,84,FOURCC('D','X','T','5'));memcpy(before,archive,archive_size);
    run();assert(g_eax==0x7777&&original_calls==1&&!decode_calls);
    fixture(4,1,0);mod_cache=mod_hit=supported=1;run();assert(g_eax==0x6000&&!memcmp(GPTR(0x40000),input_dds,dds_size)&&!decode_calls);
    /* Unknown native format, invalid version, truncated payload, partial cube. */
    for(unsigned bad=0;bad<4;bad++) {
        fixture(4,6,0);
        if(bad==0)put32(archive+0x200+46,84,FOURCC('B','A','D','!'));
        if(bad==1)put32(archive+0x200+46,40,99);
        if(bad==2)MEM32(0x5218)=dds_size-1;
        if(bad==3)put32(archive+0x200+46,112,0x600);
        memcpy(before,archive,archive_size);run();assert(!g_eax&&!original_calls);
    }
    fixture(4,1,0);memcpy(GPTR(0x8000),input_dds,dds_size);g_ecx=0x8004;
    if(!setjmp(fatal_jump)){sub_00A9CDC0();assert(0);}
    puts("PASS real ASTC4/5/6 fallback: selected entry, originals/only-copy, BGRA mips/padding/cubes, supported fast path, failures/ownership/stale metadata, mod fallback; old DXT path fails pixels");
    return 0;
}
'''


class TextureFallbackTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        out = ROOT / "build/tests/texture-fallback-texconv"
        build_probe(out)
        cls.objects = [str(p) for p in (out / "obj").glob("*.obj") if p.stem != "texconv_probe"]

    def test_archive_hook_with_real_decoder_all_editions(self):
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition), tempfile.TemporaryDirectory() as out:
                path = ROOT / "android/host/texture_native.c"
                if edition != "toe":
                    path, _ = adapt_host_source(path, Path(out), edition)
                source = "\n".join(line for line in path.read_text().splitlines() if not line.startswith("#include"))
                harness = HARNESS
                if edition != "toe":
                    addresses = load_contract(edition)["addresses"]
                    for address in ("00A9CDC0", "00CC5F50", "0047BC70", "00878FD0", "004034D0", "008C7610", "00403500"):
                        harness = harness.replace(address, addresses[address])
                compile_probe("texture-fallback-" + edition, harness.replace("/* PRODUCTION */", source), {},
                              ["/MT", "/I" + str(ROOT / "android/texconv"), *self.objects])


if __name__ == "__main__":
    unittest.main()
