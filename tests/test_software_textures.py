"""The production CPU texture hook must hand decoded BGRA to the original loader."""
from pathlib import Path
import sys
import tempfile
import unittest

from test_static_tls import ROOT, compile_probe

sys.path.insert(0, str(ROOT / "tools"))
from port_patches import adapt_host_source, load_contract


HARNESS = r'''
#define __ANDROID__ 1
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
typedef long long off_t;
typedef long long ssize_t;
static ssize_t pread(int fd,void *out,uint32_t bytes,off_t offset) {(void)fd;(void)out;(void)bytes;(void)offset;return -1;}
static int void_file_host_fd(uint32_t handle) {(void)handle;return -1;}
static uint8_t memory[0x40000], source_before[0x1000];
#define GPTR(a) (memory+(uint32_t)(a))
#define MEM32(a) (*(uint32_t *)GPTR(a))
#define FOURCC(a,b,c,d) ((uint32_t)(a)|((uint32_t)(b)<<8)|((uint32_t)(c)<<16)|((uint32_t)(d)<<24))
static uint32_t g_ecx,g_eax,g_esp;
typedef struct {uint32_t fourcc;} d3d_native_format;
static d3d_native_format fixture_native={FOURCC('H','5','A','4')};
static int fail_alloc,fail_decode,allocs,frees,calls,expected_raw,decode_calls;
static uint32_t source_size=208,original_format;
static int void_vm_readable(uint32_t a,uint32_t n) {return a>=0x100 && (uint64_t)a+n<=sizeof memory;}
static uint32_t void_galloc(uint32_t n) {if(fail_alloc)return 0;assert(n<0x10000);allocs++;memset(GPTR(0x10000),0,n);return 0x10000;}
static void void_gfree(uint32_t a) {assert(a==0x10000);frees++;}
static void void_log(const char *s,...) {(void)s;}
static void void_fatal(const char *s,...) {(void)s;abort();}
static const d3d_native_format *d3d_native_find(uint32_t f) {return f==fixture_native.fourcc?&fixture_native:NULL;}
static int d3d_native_supported(const d3d_native_format *n) {return n!=NULL;}
#define ARG(n) MEM32(g_esp+4+4*(n))
static int cache_hit, stream_oom, zip_fallback, stream_destroyed;
static void sub_0047BC70(void) {assert(g_ecx==0x5000);zip_fallback++;g_eax=0x7777;g_esp+=8;}
static int void_file_has_mod_textures(uint32_t handle) {assert(handle==0x1234);return 1;}
static uint8_t *void_file_mod_texture(uint32_t handle,uint32_t offset,uint32_t crc,uint32_t bytes) {
    assert(handle==0x1234&&offset==0x12abc&&crc==0x47234892&&bytes==208);
    if(!cache_hit)return NULL;
    uint8_t *p=malloc(bytes);assert(p);memcpy(p,source_before,bytes);return p;
}
static uint32_t void_call_guest(uint32_t va,int n,const uint32_t *args,int pops) {
    assert(va==0x00878FD0&&n==1&&*args==0x18&&!pops);return fail_alloc?0:0x6000;
}
static uint32_t void_call_guest_this(uint32_t va,uint32_t stream,int n,const uint32_t *args) {
    assert(stream==0x6000);g_ecx=stream;
    if(va==0x004034D0)assert(!n&&!args);
    else if(va==0x008C7610) {assert(n==1&&*args==208);MEM32(stream+4)=stream_oom?0:0x8000;}
    else {assert(va==0x00403500&&n==1&&*args==1);stream_destroyed++;}
    return stream;
}
static int decode(const uint8_t *dds,uint64_t size,uint32_t face,uint32_t level,uint8_t *rgba) {
    assert(!face);
    assert(dds==GPTR(0x4000) && size==208 && level<4);decode_calls++;
    if(fail_decode)return -1;
    unsigned w=8>>level,h=4>>level;if(!w)w=1;if(!h)h=1;
    for(unsigned i=0;i<w*h;i++){rgba[4*i]=(uint8_t)(10+level);rgba[4*i+1]=20;rgba[4*i+2]=30;rgba[4*i+3]=40;}
    return 0;
}
static int decode_dxt(uint32_t fourcc,const uint8_t *blocks,uint32_t w,uint32_t h,uint8_t *rgba) {
    unsigned level=(unsigned)decode_calls++,at=128;
    for(unsigned l=0;l<level;l++) {
        unsigned lw=8>>l,lh=4>>l;if(!lw)lw=1;if(!lh)lh=1;
        at+=((lw+3)/4)*((lh+3)/4)*(original_format==1?8:16);
    }
    unsigned ew=8>>level,eh=4>>level;if(!ew)ew=1;if(!eh)eh=1;
    assert(w==ew && h==eh && blocks==GPTR(0x4000+at));
    assert(fourcc==FOURCC('D','X','T','0'+original_format));
    if(fail_decode)return -1;
    for(unsigned i=0;i<w*h;i++){rgba[4*i]=(uint8_t)(10+level);rgba[4*i+1]=20;rgba[4*i+2]=30;rgba[4*i+3]=40;}
    return 0;
}
#define RTLD_NOW 2
#define RTLD_LOCAL 0
static void *dlopen(const char *name,int flags) {assert(!strcmp(name,"libtexconv.so"));(void)flags;return (void *)1;}
static void *dlsym(void *lib,const char *name) {
    assert(lib==(void *)1);
    if(!strcmp(name,"texconv_decode_converted_face"))return (void *)decode;
    assert(!strcmp(name,"texconv_decode_dxt"));return (void *)decode_dxt;
}
static void sub_00A9CDC0_lifted(void) {g_eax=6;g_esp+=4;}
static int shadow_updates;
void void_shadow_texture_loaded(void) {++shadow_updates;}
static void sub_00CC5F50_lifted(void) {
    calls++;assert(g_ecx==0x1000 && g_esp==0x3000);
    uint32_t io=0x201c,begin=MEM32(io+4),end=MEM32(io+12);
    if(expected_raw) {
        assert(begin!=0x4000 && end-begin==300);
        assert(MEM32(begin+80)==0x41 && !MEM32(begin+84) && MEM32(begin+88)==32);
        assert(MEM32(begin+92)==0xff0000 && MEM32(begin+96)==0xff00 && MEM32(begin+100)==0xff && MEM32(begin+104)==0xff000000);
        assert(!MEM32(begin+36) && MEM32(begin+28)==4);
        unsigned at=128;
        for(unsigned level=0;level<4;level++) {
            unsigned w=8>>level,h=4>>level;if(!w)w=1;if(!h)h=1;
            for(unsigned i=0;i<w*h;i++,at+=4) {
                uint8_t *p=GPTR(begin+at);assert(p[0]==30 && p[1]==20 && p[2]==10+level && p[3]==40);
            }
        }
        assert(at==300);
    } else assert(begin==0x4000 && end-begin==source_size);
    MEM32(io+16)=end;g_eax=0xabcdef;g_ecx=0x123456;g_esp+=4;
}
/* PRODUCTION */
static void setup(void) {
    memset(memory,0,sizeof memory);g_ecx=0x1000;g_esp=0x3000;
    MEM32(0x103c)=0x2000;
    for(unsigned i=4;i<=16;i+=4)MEM32(0x201c+i)=i==4||i==16?0x4000:0x40d0;
    uint32_t h=0x4000;MEM32(h)=FOURCC('D','D','S',' ');MEM32(h+4)=124;
    MEM32(h+8)=0xa1007;MEM32(h+12)=4;MEM32(h+16)=8;MEM32(h+28)=4;
    MEM32(h+36)=FOURCC('H','5','T','C');MEM32(h+40)=2;MEM32(h+44)=FOURCC('D','X','T','5');MEM32(h+48)=4;
    MEM32(h+76)=32;MEM32(h+80)=4;MEM32(h+84)=fixture_native.fourcc;MEM32(h+108)=0x401008;
    fail_alloc=fail_decode=decode_calls=0;expected_raw=1;source_size=208;
    memcpy(source_before,GPTR(h),208);
}
static void run(void) {
    sub_00CC5F50();assert(g_esp==0x3004 && g_eax==0xabcdef && g_ecx==0x123456);
    assert(!memcmp(source_before,GPTR(0x4000),source_size));
    assert(MEM32(0x2020)==0x4000 && MEM32(0x2024)==0x4000+source_size && MEM32(0x2028)==0x4000+source_size && MEM32(0x202c)==0x4000+source_size);
    assert(allocs==frees);
}
int main(void) {
    for(int mode=0;mode<4;mode++) {
        setup();cache_hit=mode!=0;fail_alloc=mode==2;stream_oom=mode==3;g_ecx=0x5000;
        MEM32(0x5018)=0x1234;MEM32(0x500c)=0x5100;ARG(0)=2;MEM32(0x5108)=0x5200;
        MEM32(0x5210)=0x47234892;MEM32(0x5218)=208;MEM32(0x522a)=0x12abc;
        void_open_mod_texture();assert(g_esp==0x3008);
        if(mode==1)assert(g_eax==0x6000&&!memcmp(GPTR(0x8000),source_before,208));
        else assert(g_eax==0x7777);
    }
    assert(zip_fallback==3&&stream_destroyed==1);
    setup();g_ecx=0;sub_00A9CDC0();assert(!shadow_updates);
    g_ecx=0x4004;g_esp=0x3000;sub_00A9CDC0();
    assert(shadow_updates==1&&g_eax==5&&g_esp==0x3004);
    setup();run();assert(decode_calls==4);
    setup();fail_alloc=1;expected_raw=0;run();assert(!decode_calls);
    setup();fail_decode=1;expected_raw=0;run();assert(decode_calls==1);
    setup();MEM32(0x4024)=0;memcpy(source_before,GPTR(0x4000),208);expected_raw=0;run();assert(!decode_calls);
    setup();MEM32(0x4010)=0xffffffff;memcpy(source_before,GPTR(0x4000),208);expected_raw=0;run();assert(!decode_calls);
    for(original_format=1;original_format<=5;original_format++) {
        setup();memset(GPTR(0x4020),0,44);MEM32(0x4054)=FOURCC('D','X','T','0'+original_format);
        source_size=original_format==1?168:208;
        MEM32(0x2024)=MEM32(0x2028)=0x4000+source_size;
        memcpy(source_before,GPTR(0x4000),source_size);run();assert(decode_calls==4);
    }
    puts("PASS software DDS: original DXT1-5 and converted, all mips/tiny levels, BGRA, original loader/stream/guest ABI, unchanged source, OOM/decode failure/native fallback");
    return 0;
}
'''


class SoftwareTexturesTest(unittest.TestCase):
    def test_converted_dds_reaches_original_cpu_loader_as_bgra(self):
        source = (ROOT / "android/host/texture_native.c").read_text()
        source = "\n".join(line for line in source.splitlines() if not line.startswith("#include"))
        compile_probe("software-textures", HARNESS.replace("/* PRODUCTION */", source), {})

    def test_legacy_cpu_loader_decodes_original_and_converted_dds(self):
        for edition in ("vanilla", "hof"):
            with self.subTest(edition=edition), tempfile.TemporaryDirectory() as out:
                file, _ = adapt_host_source(ROOT / "android/host/texture_native.c", Path(out), edition)
                source = "\n".join(line for line in file.read_text().splitlines() if not line.startswith("#include"))
                addresses = load_contract(edition)["addresses"]
                harness = HARNESS
                for address in ("00A9CDC0", "00CC5F50", "0047BC70", "00878FD0", "004034D0", "008C7610", "00403500"):
                    harness = harness.replace(address, addresses[address])
                compile_probe("software-textures-" + edition, harness.replace("/* PRODUCTION */", source), {})


if __name__ == "__main__":
    unittest.main()
