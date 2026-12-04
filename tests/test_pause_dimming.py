"""Exercise the mapped fader-only coverage hook, without a renderer/device."""
import sys
import unittest
from pathlib import Path
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe
sys.path.insert(0, str(ROOT / "tools"))
from port_patches import adapt_host_source, adapt_generated_source, load_contract
from editions import generated_root

# Independently identified CFullScreenFader::Draw calls in each original.
FACTS = {"toe": ("00795490", "0079559D", "007955A2", "00A47580"),
         "vanilla": ("0073F900", "0073FA10", "0073FA15", "00AA01B0"),
         "hof": ("0073BEA0", "0073BFB0", "0073BFB5", "00A43DE0")}

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <math.h>
#include <string.h>
#include <stdio.h>
static unsigned char memory[4096];
#define MEM32(a) (*(uint32_t *)(memory+(a)))
#define MEMF(a) (*(float *)(memory+(a)))
static int writable=1,calls;
static int void_vm_writable(uint32_t a,uint32_t n){return writable&&a&&((uint64_t)a+n<=sizeof memory);}
/* ACTUAL */
static void original(void){++calls;}
#define RECOMP_CALL(f) original()
static void seam(void){uint32_t esp=128;
/* SEAM */
}
int main(void){
 assert((truncf(768.f)-.5)*2160./768.+.5 < 2160.-.5);
 assert((truncf(614.4f)-.5)*1080./614.4+.5 < 1080.-.5);
 MEM32(128)=256;
 for(int ui=50;ui<=200;++ui)for(int ph=270;ph<=2160;ph+=27){
  float h=76800.f/ui;
  MEMF(256)=0;MEMF(260)=0;MEMF(264)=1024;MEMF(268)=h;
  seam();assert(MEMF(256)==0&&MEMF(260)==0);
  /* Original builder truncates, subtracts 0.5 logical units, then its
     projection scales to pixels; the host adds the D3D half pixel. */
  double bottom=(truncf(MEMF(268))-.5)*(double)ph/h+.5;
  assert(bottom>=ph-.0001); /* covers the last centre, even under MSAA */
 }
 const int sizes[][2]={{2340,1080},{1920,1080},{2400,1080},{1280,720},{2048,1536}};
 for(int ui=50;ui<=200;++ui)for(unsigned i=0;i<sizeof sizes/sizeof sizes[0];++i){
  int pw=sizes[i][0],ph=sizes[i][1];
  /* Legacy faders keep their own fixed projection, independently of UI scale.
     ToE reads the scaled virtual canvas through sub_00B29070. */
  float w=1024,h=768;
  if(TOE){w=(float)(floor(768.*pw/ph+(double).99f)*100./ui);h=76800.f/ui;}
  MEMF(256)=0;MEMF(260)=0;MEMF(264)=w;MEMF(268)=h;
  seam();assert(MEMF(256)==0&&MEMF(260)==0);
  double right=(truncf(MEMF(264))-.5)*(double)pw/w+.5;
  double bottom=(truncf(MEMF(268))-.5)*(double)ph/h+.5;
  assert(right>=pw-.0001);assert(bottom>=ph-.0001);
 }
 /* Independent regression controls: the old right edge cuts the last pixel
    in legacy at UI100, and in ToE's dynamic canvas at UI200. */
 assert((1024.-.5)*2340./1024.+.5 < 2340.-.5);
 assert((truncf(832.f)-.5)*2340./832.+.5 < 2340.-.5);
 MEMF(264)=1024;MEMF(268)=614.4f;writable=0;seam();assert(MEMF(264)==1024&&MEMF(268)==614.4f);writable=1;
 const float invalid[]={NAN,INFINITY,-1,0,16385};
 for(unsigned i=0;i<sizeof invalid/sizeof invalid[0];++i){
  MEMF(264)=invalid[i];MEMF(268)=invalid[i];seam();
  assert(isnan(invalid[i]) ? isnan(MEMF(264))&&isnan(MEMF(268)) : MEMF(264)==invalid[i]&&MEMF(268)==invalid[i]);
 }
 void_touch_dimming_rect(4092);void_touch_dimming_rect(0);
 MEMF(268)=NAN;seam();assert(isnan(MEMF(268)));
 MEMF(268)=INFINITY;seam();assert(isinf(MEMF(268)));
 MEMF(268)=-1;seam();assert(MEMF(268)==-1);
 assert(calls>10000);puts("PASS mapped fader seam/coverage: UI50..200, render heights270..2160, last rows/columns covered, origins unchanged");
}
'''

class PauseDimmingTests(unittest.TestCase):
    def test_mapped_fader_coverage(self):
        for edition, (draw, call, site, builder) in FACTS.items():
            with self.subTest(edition=edition):
                path, _ = adapt_host_source(ROOT / "android/host/touch_render.c",
                    ROOT / "build/tests/pause-dimming" / edition, edition)
                source = path.read_text(encoding="utf-8")
                code = function(source, "void void_touch_dimming_rect(")
                patches = [p for p in load_contract(edition)["generated_patches"]
                           if p["function"] == "sub_"+draw and "void_touch_dimming_rect" in p["new"]]
                self.assertEqual(len(patches), 1)
                seam = patches[0]["new"]
                harness = ("#define TOE " + str(int(edition == "toe")) + "\n" + HARNESS).replace("/* ACTUAL */", code).replace("/* SEAM */", seam)
                compile_probe("pause_dimming_"+edition, harness, {})
                files = list((generated_root(edition) / "game-x86").glob("game_*.c"))
                body = next(function(p.read_text(), "void sub_"+draw+"(") for p in files if "void sub_"+draw+"(void) {" in p.read_text())
                self.assertIn("RECOMP_CALL(sub_"+builder+"); /* 0x"+call, body)
                patched = adapt_generated_source(("void sub_"+draw+"(void) {\n"+patches[0]["old"]+"\n}\n").encode(), "game", edition)
                self.assertIn(seam.encode(), patched)
                self.assertIn("0x"+site, body)
                builder_body = next(function(p.read_text(), "void sub_"+builder+"(") for p in files if "void sub_"+builder+"(void) {" in p.read_text())
                self.assertIn("fp_to_int(fp_pop())", builder_body)
                self.assertIn("fistp dword ptr", builder_body)

if __name__ == "__main__":
    unittest.main()
