"""Packed lighting versus the former scalar loop, including wrap/shift/clamp edges."""
from pathlib import Path
import sys
import unittest

from test_mmx_packed import CLANG, command, environment, pc_header

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include "recomp_types.h"
#include "colour.h"
static uint32_t scalar(uint64_t base,uint64_t fc,uint64_t bc,int16_t f,int16_t b) {
    uint32_t value=0;
    for(unsigned k=0;k<4;k++) {
        int16_t d=(int16_t)(uint16_t)((uint16_t)(base>>(16*k))+
            (uint16_t)(((int32_t)(int16_t)(fc>>(16*k))*f)>>16)+
            (uint16_t)(((int32_t)(int16_t)(bc>>(16*k))*b)>>16));
        int d4=d>>4;
        value|=(uint32_t)(d4<0?0:d4>255?255:d4)<<(8*k);
    }
    return value;
}
static uint64_t state=0x9e3779b97f4a7c15ull;
static uint64_t rnd(void){state^=state<<13;state^=state>>7;state^=state<<17;return state;}
int main(void) {
    unsigned n=0;
    const uint16_t edge[]={0,1,15,16,255,4095,4096,32767,32768,65520,65535};
    for(unsigned i=0;i<1000000;i++) {
        uint64_t base=rnd(),fc=rnd(),bc=rnd();int16_t f=(int16_t)rnd(),b=(int16_t)rnd();
        if(light_colour(base,fc,bc,f,b)!=scalar(base,fc,bc,f,b))return 1;
        n++;
    }
    for(unsigned x=0;x<11;x++)for(unsigned y=0;y<11;y++)for(unsigned z=0;z<11;z++) {
        uint64_t base=(uint64_t)edge[x]*0x0001000100010001ull;
        uint64_t fc=(uint64_t)edge[y]*0x0001000100010001ull;
        uint64_t bc=(uint64_t)edge[z]*0x0001000100010001ull;
        for(unsigned f=0;f<11;f++)for(unsigned b=0;b<11;b++) {
            if(light_colour(base,fc,bc,(int16_t)edge[f],(int16_t)edge[b])!=
               scalar(base,fc,bc,(int16_t)edge[f],(int16_t)edge[b]))return 2;
            n++;
        }
    }
    printf("PASS %u bit-exact random/edge packed lighting cases\n",n);return 0;
}
'''

class VertexLightColourTest(unittest.TestCase):
    def test_random_and_edges(self):
        out=ROOT/'build/tests/vertex-light-colour';out.mkdir(parents=True,exist_ok=True)
        source=(ROOT/'android/host/vertex_native.c').read_text(encoding='utf8')
        start=source.index('static inline uint32_t light_colour(')
        end=source.index('\n}\n',start)+3
        (out/'colour.h').write_text(source[start:end],encoding='utf8')
        (out/'recomp_types.h').write_text(pc_header((ROOT/'android/runtime/recomp_types.h').read_text()),encoding='utf8')
        (out/'probe.c').write_text(HARNESS,encoding='utf8')
        env,linker=environment('x64')
        command([CLANG,'/nologo','/W0','/O2','/std:c11','/D_CRT_SECURE_NO_WARNINGS',
                 '/clang:-fwrapv','/clang:-fno-strict-aliasing','/c','probe.c','/Foprobe.obj'],out,env)
        command([linker,'/nologo','probe.obj','/OUT:probe.exe'],out,env)
        result=command([out/'probe.exe'],out,env)
        self.assertIn('PASS 1161051',result.stdout)

if __name__=='__main__':
    unittest.main()
