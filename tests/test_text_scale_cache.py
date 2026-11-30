"""Execute each edition's CWindowTextView layout/cache decision, not a font renderer.

The native copy constructor retains the CML and +11C/+120 cache fields. The
fixture models that copy and the rectangle/base-layout/refresh callbacks; it
executes the actual lifted cache decision with the normal generated patches.
"""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import unittest

from test_d3d_lifecycle import function
from test_static_tls import compile_probe

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build_android
import build_windows
import port_patches
import prepare_windows_runtime
from editions import generated_root

# Independently inspected CWindowTextView vtables and layout functions:
# ToE E81BFC/+24 -> B95940; Vanilla E53260/+24 -> B03250;
# HoF E2BCD8/+24 -> B0AEA0. Rect getters are edition-specific IWindow slots.
LAYOUTS = {
    "toe": ("00B95940", "game_0591.c", 0xD4),
    "vanilla": ("00B03250", "game_0569.c", 0xC8),
    "hof": ("00B0AEA0", "game_0574.c", 0xD0),
}

STATIC_LAYOUTS = {
    "toe": ("00B8F910", "game_0589.c"),
    "vanilla": ("009B7FD0", "game_0462.c"),
    "hof": ("00B05850", "game_0572.c"),
}

REFRESHES = {
    "toe": (("00B8F7B0", "game_0589.c"), ("00B95AC0", "game_0591.c")),
    "vanilla": (("009B7E70", "game_0462.c"), ("00B033D0", "game_0569.c")),
    "hof": (("00B056F0", "game_0572.c"), ("00B0B020", "game_0574.c")),
}

FONT_BIND_SITES = {
    "toe": ("00B8F88F", "00B95B99"),
    "vanilla": ("009B7F4F", "00B034A9"),
    "hof": ("00B057CF", "00B0B0F9"),
}

STATIC_PROBE = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned char memory[0x1100000];
#define VOID_GUEST_BASE ((uintptr_t)memory)
#define RECOMP_X87_WINDOW
#define RECOMP_GENERATED_CODE
#include "runtime.h"
/* STATE */
enum { WINDOW=0x10000, CLONE=0x11000, PARENT_RECT=0x23000, STACK=0x80000 };
static uint32_t active=WINDOW;
static unsigned refreshes;
static float refreshed_x,refreshed_y;
static void fixture_call(unsigned target);
#undef RECOMP_CALL
#define RECOMP_CALL(fn) fixture_call((unsigned)strtoul(&(#fn)[4],NULL,16))
/* ACTUAL */
static void fixture_call(unsigned target) {
 assert(target==REFRESH&&g_ecx==active);
 /* CText's CML builder, also reached by ordinary static text and buttons. */
 refresh_keys();
 ++refreshes;
 refreshed_x=MEMF(PHYSICAL_X)/MEMF(VIRTUAL_X);
 refreshed_y=MEMF(PHYSICAL_Y)/MEMF(VIRTUAL_Y);
}
static void layout(float pw,float ph,float vw,float vh,float before,float after,unsigned wanted) {
 MEMF(PHYSICAL_X)=pw;MEMF(PHYSICAL_Y)=ph;MEMF(VIRTUAL_X)=vw;MEMF(VIRTUAL_Y)=vh;
 MEMF(active+0x54)=MEMF(active+0x58)=0;MEMF(active+0x5C)=before;MEMF(active+0x60)=26;
 MEMF(PARENT_RECT)=MEMF(PARENT_RECT+4)=0;MEMF(PARENT_RECT+8)=after;MEMF(PARENT_RECT+12)=26;
 g_esp=STACK;g_ecx=active;MEM32(STACK)=RECOMP_RETADDR;MEM32(STACK+4)=PARENT_RECT;
 g_ebx=0x22334455;g_esi=0x33445566;g_edi=0x44556677;g_ebp=0x55667788;
 fp_set_cw(0x0C7F);g_fp_sp=128;g_fp_top=0;refreshes=0;
 LAYOUT();
 assert(g_esp==STACK+8&&g_ebx==0x22334455&&g_esi==0x33445566&&g_edi==0x44556677&&g_ebp==0x55667788);
 assert(g_fp_sp==128&&g_fp_top==0&&g_fpu_cw==0x0C7F);
 if(refreshes!=wanted)fprintf(stderr,"static refreshes %u != %u at %.3fx%.3f / %.3fx%.3f\n",refreshes,wanted,pw,ph,vw,vh);
 assert(refreshes==wanted);
 if(wanted)assert(refreshed_x==pw/vw&&refreshed_y==ph/vh);
}
int main(void) {
 MEMF(WINDOW+0x68)=MEMF(WINDOW+0x6C)=NAN;
 /* Resource labels built on a loading canvas must rebuild at map UI200. */
 layout(2424,1080,1724,768,120,120,1);layout(2424,1080,1724,768,120,120,0);
 layout(2424,1080,862,384,120,120,1);layout(2424,1080,862,384,120,120,0);
 /* A text/style setter can rebuild a covered map on another screen's canvas. */
 MEMF(VIRTUAL_X)=1724;MEMF(VIRTUAL_Y)=768;fixture_call(REFRESH);
 layout(2424,1080,862,384,120,120,1);layout(2424,1080,862,384,120,120,0);
 memcpy(GPTR(CLONE),GPTR(WINDOW),0x78);active=CLONE;
 /* A retained/copied label returning from town or a modal, with unchanged width. */
 layout(2424,1080,1724,768,120,120,1);layout(2424,1080,1724,768,120,120,0);
 layout(1212,540,1724,768,120,120,1);layout(2424,1080,1724,768,120,120,1);
 layout(2424,1080,1740,768,120,120,1);layout(2424,1080,1740,768.5f,120,120,1);
 layout(2424,1080,1740,768.5f,120,100,1);layout(2424,1080,1740,768.5f,100,100,0);
 layout(1600,1200,800,600,100,100,1);layout(800,600,400,300,100,100,0);
 layout(2345,987,1234.5f,567.25f,100,100,1);
 for(unsigned i=0;i<120;++i)layout(2345,987,1234.5f,567.25f,100,100,0);
 puts("PASS actual CText cache: loading/map/town/modal ratios, copied cache, physical and independent axes, wrapping, stable fractional keys, RET/GPR/x87 ABI");
 return 0;
}
'''

PROBE = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned char memory[0x1100000];
#define VOID_GUEST_BASE ((uintptr_t)memory)
#define RECOMP_X87_WINDOW
#define RECOMP_GENERATED_CODE
#include "runtime.h"
/* STATE */
enum { WINDOW=0x10000, CLONE=0x11000, VB=0x20000, IVT=0x21000, VT=0x22000,
       PARENT_RECT=0x23000, STACK=0x80000, GET_RECT=1, REFRESH=2 };
static uint32_t active=WINDOW;
static unsigned refreshes, base_calls;
static float old_width, new_width, refreshed_x, refreshed_y;
static void fixture_call(unsigned target);
#undef RECOMP_CALL
#undef RECOMP_ICALL
#define RECOMP_CALL(fn) fixture_call((unsigned)strtoul(&(#fn)[4],NULL,16))
#define RECOMP_ICALL(va) fixture_call((unsigned)(va))
/* ACTUAL */
static void fixture_call(unsigned target) {
 PUSH32(g_esp,RECOMP_RETADDR);
 if(target==GET_RECT) {
  assert(g_ecx==active+0x200);
  uint32_t output=MEM32(g_esp+4);
  MEMF(output)=MEMF(output+4)=0;
  MEMF(output+8)=base_calls?new_width:old_width;MEMF(output+12)=26;
  g_eax=output;g_esp+=8;return;
 }
 if(target==BASE) {
  assert(g_ecx==active&&MEM32(g_esp+4)==PARENT_RECT&&!base_calls);
  ++base_calls;g_esp+=8;return;
 }
 if(target==REFRESH) {
  assert(g_ecx==active&&base_calls==1);
  refresh_keys();
  ++refreshes;
  /* Modeled CML rebuild, not an actual glyph/font acceptance claim. */
  refreshed_x=MEMF(PHYSICAL_X)/MEMF(VIRTUAL_X);
  refreshed_y=MEMF(PHYSICAL_Y)/MEMF(VIRTUAL_Y);
  g_esp+=4;return;
 }
 fprintf(stderr,"unexpected callback %08X\n",target);abort();
}
static void dimensions(float pw,float ph,float vw,float vh) {
 MEMF(PHYSICAL_X)=pw;MEMF(PHYSICAL_Y)=ph;MEMF(VIRTUAL_X)=vw;MEMF(VIRTUAL_Y)=vh;
}
static void layout(float before,float after,unsigned wanted) {
 old_width=before;new_width=after;base_calls=refreshes=0;
 g_esp=STACK;g_ecx=active;MEM32(STACK)=RECOMP_RETADDR;MEM32(STACK+4)=PARENT_RECT;
 g_eax=0x11223344;g_ebx=0x22334455;g_esi=0x33445566;g_edi=0x44556677;g_ebp=0x55667788;
 fp_set_cw(0x0C7F);g_fp_sp=128;g_fp_top=0;
 LAYOUT();
 assert(g_esp==STACK+8&&g_ebx==0x22334455&&g_esi==0x33445566&&g_edi==0x44556677&&g_ebp==0x55667788);
 assert(g_fp_sp==128&&g_fp_top==0&&g_fpu_cw==0x0C7F&&base_calls==1);
 if(refreshes!=wanted)fprintf(stderr,"refreshes %u != %u at physical %.3fx%.3f / virtual %.3fx%.3f\n",refreshes,wanted,MEMF(PHYSICAL_X),MEMF(PHYSICAL_Y),MEMF(VIRTUAL_X),MEMF(VIRTUAL_Y));
 assert(refreshes==wanted);
 if(wanted) {
  assert(refreshed_x==MEMF(PHYSICAL_X)/MEMF(VIRTUAL_X));
  assert(refreshed_y==MEMF(PHYSICAL_Y)/MEMF(VIRTUAL_Y));
 }
}
int main(void) {
 MEM32(WINDOW)=VT;MEM32(VT+4)=REFRESH;
 MEM32(WINDOW+0x10)=VB;MEM32(VB+8)=0x1F0;
 MEM32(WINDOW+0x200)=IVT;MEM32(IVT+RECT_SLOT)=GET_RECT;
 MEMF(WINDOW+0x11C)=MEMF(WINDOW+0x120)=NAN;
 dimensions(2400,1080,1707,768);layout(200,200,1);layout(200,200,0);
 /* An enlarged template is laid out and then cloned with a cached CML. */
 dimensions(2400,1080,1138,512);layout(200,200,1);layout(200,200,0);
 /* A direct CML refresh must update its key even without a layout call. */
 dimensions(2400,1080,1707,768);refresh_keys();
 dimensions(2400,1080,1138,512);layout(200,200,1);layout(200,200,0);
 memcpy(GPTR(CLONE),GPTR(WINDOW),0x12C);
 MEM32(CLONE+0x200)=IVT;active=CLONE;
 /* Same physical size and virtual rectangle width: only the scale changed. */
 dimensions(2400,1080,1707,768);layout(200,200,1);layout(200,200,0);
 /* Physical-only resize must not be lost when fixing virtual-only resize. */
 dimensions(1200,540,1707,768);layout(200,200,1);layout(200,200,0);
 dimensions(2400,1080,1707,768);layout(200,200,1);
 /* Independent axes, including a stable width and changing height. */
 dimensions(2400,1080,1724,768);layout(200,200,1);layout(200,200,0);
 dimensions(2400,1080,1724,768.5f);layout(200,200,1);layout(200,200,0);
 /* Width-dependent wrapping is still the original independent invalidation. */
 layout(200,180,1);layout(180,180,0);
 /* Equal pixel/UI-unit ratios need no rebuild despite proportional resize. */
 dimensions(1600,1200,800,600);layout(200,200,1);
 dimensions(800,600,400,300);layout(200,200,0);
 /* Fractional keys must compare at the stored float precision, not thrash. */
 dimensions(2345,987,1234.5f,567.25f);layout(200,200,1);
 for(unsigned i=0;i<16;++i)layout(200,200,0);
 puts("PASS actual edition text layout: virtual/physical-only resize, modeled copied CML cache, independent axes, native wrap invalidation, stable/fractional ratios and RET/GPR/x87 ABI");
 return 0;
}
'''


class TextScaleCacheTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        core = (ROOT / "android/host/core.c").read_text()
        cls.state = core[core.index("VOID_HIDDEN uint32_t g_eax"):core.index("#define VOID_ENTER_RING")]
        cls.runtime = prepare_windows_runtime.platform_header((ROOT / "android/runtime/recomp_types.h").read_text())
        cls.compiler, _, _ = build_windows.compiler_environment()
        cls.flags = ["/clang:-Wno-unused-variable", "/clang:-Wno-unused-label", "/clang:-Wno-unused-function"]

    def actual(self, edition):
        address, filename, slot = LAYOUTS[edition]
        path = generated_root(edition, ROOT) / "game-x86" / filename
        if not path.is_file():
            self.skipTest("Original generated input required: " + edition)
        body = function(path.read_text(), "void sub_" + address + "(")
        body = build_android.round_x87_precision(build_android.guard_fpu_memory(body.encode()))
        body = port_patches.adapt_generated_source(body, "game", edition).decode()
        calls = re.findall(r"RECOMP_CALL\(sub_([0-9A-F]{8})\)", body)
        self.assertEqual(len(calls), 1)
        mapping = port_patches.load_contract(edition).get("addresses", {})
        globals_ = {name: mapping.get(original, original) for name, original in (
            ("VIRTUAL_X", "00F74BE0"), ("VIRTUAL_Y", "00F74BE4"),
            ("PHYSICAL_X", "00F74BF0"), ("PHYSICAL_Y", "00F74BF4"))}
        definitions = "\n".join("#define " + k + " 0x" + v + "u" for k, v in globals_.items())
        definitions += "\n#define BASE 0x" + calls[0] + "u\n#define RECT_SLOT " + str(slot)
        definitions += "\n#define LAYOUT sub_" + address + "\n"
        return definitions, body, globals_

    def refresh_keys(self, edition, kind):
        address, filename = REFRESHES[edition][kind]
        raw = (generated_root(edition, ROOT) / "game-x86" / filename).read_text()
        body = function(raw, "void sub_" + address + "(")
        adapted = build_android.round_x87_precision(build_android.guard_fpu_memory(body.encode()))
        adapted = port_patches.adapt_generated_source(adapted, "game", edition).decode()
        # Execute the actual metadata writes at CML font binding; glyph building is modeled.
        writes = re.findall(r"    MEM32\(esi \+ 0x(?:68|6C|11C|120)\) = sse_u32\([^;\n]+;", adapted)
        return "\nstatic void refresh_keys(void) { uint32_t esi=active;\n" + "\n".join(writes) + "\n}\n"

    def probe(self, label, definitions, body):
        body += self.refresh_keys(label.split("-")[0], 1)
        harness = PROBE.replace("/* STATE */", self.state).replace("/* ACTUAL */", definitions + body)
        compile_probe("text-scale-cache-" + label, harness, {"runtime.h": self.runtime}, self.flags, self.compiler)

    def test_actual_layout_cache_each_edition(self):
        for edition in LAYOUTS:
            with self.subTest(edition=edition):
                definitions, body, _ = self.actual(edition)
                self.probe(edition, definitions, body)

    def test_actual_static_text_cache_each_edition(self):
        for edition, (address, filename) in STATIC_LAYOUTS.items():
            with self.subTest(edition=edition):
                path = generated_root(edition, ROOT) / "game-x86" / filename
                if not path.is_file():
                    self.skipTest("Original generated input required: " + edition)
                body = function(path.read_text(), "void sub_" + address + "(")
                body = build_android.round_x87_precision(build_android.guard_fpu_memory(body.encode()))
                body = port_patches.adapt_generated_source(body, "game", edition).decode()
                calls = re.findall(r"RECOMP_CALL\(sub_([0-9A-F]{8})\)", body)
                self.assertEqual(len(calls), 1)
                mapping = port_patches.load_contract(edition)["addresses"]
                definitions = "\n".join("#define " + name + " 0x" + mapping.get(original, original) + "u"
                    for name, original in (("PHYSICAL_X", "00F74BF0"), ("PHYSICAL_Y", "00F74BF4"),
                                           ("VIRTUAL_X", "00F74BE0"), ("VIRTUAL_Y", "00F74BE4")))
                definitions += "\n#define REFRESH 0x" + calls[0] + "u\n#define LAYOUT sub_" + address + "\n"
                body += self.refresh_keys(edition, 0)
                harness = STATIC_PROBE.replace("/* STATE */", self.state).replace("/* ACTUAL */", definitions + body)
                compile_probe("static-text-scale-" + edition, harness, {"runtime.h": self.runtime}, self.flags, self.compiler)

    def test_all_resolution_cache_entries_include_virtual_scale(self):
        # Discover physical-size comparisons/copies, including lifted tail entries.
        # Getters/converters do not cache dimensions and must keep physical pixels.
        for edition in LAYOUTS:
            mapping = port_patches.load_contract(edition)["addresses"]
            physical = [mapping.get(a, a).lstrip("0") for a in ("00F74BF0", "00F74BF4")]
            folder = generated_root(edition, ROOT) / "game-x86"
            if not folder.is_dir():
                self.skipTest("Original generated input required: " + edition)
            sites = FONT_BIND_SITES[edition]
            paths = (subprocess.check_output(["rg", "-l", "|".join("0x" + a for a in physical + list(sites)),
                                             str(folder), "-g", "game_*.c"], text=True).splitlines()
                     if shutil.which("rg") else folder.glob("game_*.c"))
            caches = []
            bindings = []
            for path in paths:
                for body in re.split(r"(?m)^(?=void sub_[0-9A-F]{8}\(void\) \{)", Path(path).read_text()):
                    for kind, site in enumerate(sites):
                        call = re.search(r"    RECOMP_CALL\([^\n]+/\* 0x" + site + r": call[^\n]+", body)
                        if not call:
                            continue
                        adapted = build_android.round_x87_precision(build_android.guard_fpu_memory(body.encode()))
                        adapted = port_patches.adapt_generated_source(adapted, "game", edition).decode()
                        before = adapted[:adapted.index(call[0])]
                        offsets = ("68", "6C") if kind == 0 else ("11C", "120")
                        writes = re.findall(r"MEM32\(esi \+ 0x(?:" + "|".join(offsets) +
                                            r")\) = sse_u32\([^;\n]+;", before)
                        self.assertEqual(len(writes), 2, (edition, body.splitlines()[0], site))
                        bindings.append(body.splitlines()[0])
                    copies = []
                    for address in physical:
                        copy = re.search(r"(e\w+) = MEM32\(0x" + address + r"\);[^\n]*\n(?:    [^\n]*\n){0,2}?"
                                         r"    MEM32\((e\w+ \+ 0x[0-9A-F]+)\) = \1;", body)
                        if copy and "fp_push(*(float*)&MEM32(" + copy[2] + "))" in body:
                            copies.append(copy)
                    if len(copies) != 2 or "FPU_CMP" not in body:
                        continue
                    caches.append(body.splitlines()[0])
                    adapted = build_android.round_x87_precision(build_android.guard_fpu_memory(body.encode()))
                    adapted = port_patches.adapt_generated_source(adapted, "game", edition).decode()
                    for address in physical:
                        with self.subTest(edition=edition, entry=body.splitlines()[0], address=address):
                            self.assertNotIn("fp_push(*(float*)&MEM32(0x" + address + "));", adapted)
                            self.assertNotRegex(adapted, r"= MEM32\(0x" + address + r"\);")
            self.assertGreaterEqual(len(caches), 2, edition)
            self.assertEqual(len(bindings), 2 if edition == "toe" else 4, edition)
            print(edition + " audited all physical-resolution caches: " + ", ".join(caches))

    def test_bad_keys_fail_at_runtime_each_edition(self):
        for edition in LAYOUTS:
            definitions, body, globals_ = self.actual(edition)
            for mutation in ("physical_only", "virtual_only", "physical_y_only"):
                with self.subTest(edition=edition, mutation=mutation):
                    changed = body
                    for axis in ("X", "Y"):
                        if mutation == "physical_y_only" and axis != "Y":
                            continue
                        physical, virtual = (globals_[kind + axis].lstrip("0") for kind in ("PHYSICAL_", "VIRTUAL_"))
                        ratio = "*(float*)&MEM32(0x" + physical + ") / *(float*)&MEM32(0x" + virtual + ")"
                        self.assertEqual(changed.count(ratio), 2)
                        wrong = ("1.0f / *(float*)&MEM32(0x" + virtual + ")" if mutation == "virtual_only"
                                 else "*(float*)&MEM32(0x" + physical + ")")
                        changed = changed.replace(ratio, wrong)
                    with self.assertRaisesRegex(AssertionError, "Assertion failed"):
                        self.probe(edition + "-" + mutation, definitions, changed)


if __name__ == "__main__":
    unittest.main()
