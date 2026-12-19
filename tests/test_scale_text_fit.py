"""Measured scenario/loading text fitting, with independent original PE/schema facts."""
import re
import struct
import sys
import unittest
import xml.etree.ElementTree as ET
import io
import zipfile
from pathlib import Path

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe
from test_legacy_ui import generated_body

sys.path.insert(0, str(ROOT / 'tools'))
import port_patches
import port_ui
from editions import game_directory, generated_root


def title_atlas_fixture(edition):
    """Use the original Russian Header22 atlas and serialized glyph rectangles.

    Keep real per-letter padding, bearings, advances and compressed alpha.
    Header22's original line height is 26, with descender 4: a requested
    11-pixel font uses scale 11/(26-4), not a 25-pixel whole-title calibration.
    """
    from PIL import Image
    def resource(name):
        for path in sorted(game_directory(edition).rglob('*texts.pak'), reverse=True):
            with zipfile.ZipFile(path) as archive:
                names = {entry.lower(): entry for entry in archive.namelist()}
                if name.lower() in names:
                    return archive.read(names[name.lower()])
        raise FileNotFoundError(edition + ': ' + name)

    font = ET.fromstring(resource('UI/Fonts/Header_22.(Font).xdb'))
    binary = resource('bin/fonts/' + font.findtext('uid'))
    assert b'\x0a\x08' + struct.pack('<I', 26) in binary
    assert b'\x10\x08' + struct.pack('<I', 4) in binary
    keys = re.search(rb'(?:\x01\x04..){200,}', binary, re.S)
    chars = [struct.unpack_from('<H', keys[0], at + 2)[0] for at in range(0, len(keys[0]), 4)]
    at, rectangles = keys.end(), []
    while binary[at:at+2] == b'\x02\x38':
        rectangles.append(struct.unpack_from('<7i', binary, at + 2))
        at += 30
    assert len(chars) == len(rectangles) == 225
    glyphs = dict(zip(chars, rectangles))
    dds = resource('UI/Fonts/Header_22.(Texture).dds')
    image = Image.open(io.BytesIO(dds))
    assert dds[84:88] == b'DXT3'
    text = 'Выбрать свою игру'
    rows = [glyphs[ord(c)] for c in text]
    alpha_boxes = [image.crop(r[:4]).getchannel('A').getbbox() for r in rows]
    ink_h = max(b[3] for b in alpha_boxes if b) - min(b[1] for b in alpha_boxes if b)
    data = ','.join(str(b) for b in dds[128:])
    rects = ','.join('{' + ','.join(str(v) for v in row) + '}' for row in rows)
    return (f'#define TITLE_ATLAS_W {image.width}\n#define TITLE_ATLAS_H {image.height}\n'
            f'#define TITLE_INK_H {ink_h}\nstatic const unsigned char title_atlas[]={{{data}}};\n'
            f'static const int title_rects[][7]={{{rects}}};\n')


INK_HELPERS = (
    'static int scale_font_image(', 'static unsigned scale_alpha_pixel(',
    'static int scale_text_ink(', 'static uint32_t scale_ink_hash(', 'static float scale_scenario_edge(',
    'static float scale_scenario_top(', 'static float scale_scenario_header_limit(', 'static int scale_scenario_build(')
INK_TYPES = ('typedef struct { uint32_t data, width, height, pitch, format; } scale_alpha_image;\n'
             'typedef struct { float box[4], glyphs[256][4]; unsigned count; } scale_ink_bounds;\n')


PROBE = r'''
#include <assert.h>
#include <stdlib.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define LOADING_TEXT_H 313.0
static unsigned char memory[0x1200000];
#define GPTR(a) (memory+(uint32_t)(a))
#define MEM32(a) (*(uint32_t*)GPTR(a))
#define MEM8(a) (*(uint8_t*)GPTR(a))
#define MEMF(a) (*(float*)GPTR(a))
static void fixture_log(const char *s,...){(void)s;}
#define VLOG(...) fixture_log(__VA_ARGS__)
#include "title_atlas.h"
typedef struct { const char *name; int count; const void *methods; uint32_t vtable; } fixture_class;
typedef struct { fixture_class *cls; uint32_t guest; int refs; void (*destroy)(void *); } void_com_object;
typedef struct { int unused; } d3d_native_format;
typedef struct { void_com_object com; uint32_t *sysmem,width,height,format; const d3d_native_format *native; } d3d_texture;
typedef struct { void_com_object com; uint32_t *sysmem,width,height,format; struct {const d3d_native_format *native;} img; } h5r_texture;
static fixture_class texture_class={"IDirect3DTexture9",0,NULL,0};
static uint32_t title_storage[1];
static h5r_texture title_texture;
static d3d_texture old_title_texture;
static int modern_texture=1,scale_percent=100;
static void *void_com_host(uint32_t texture);
static uint32_t g_cur_func;
#define MAX_OBJECTS 65536
static void *objects[MAX_OBJECTS];
static void void_lift_trap(uint32_t caller,const char *reason){(void)caller;fprintf(stderr,"%s\n",reason);abort();}
static int h5r_is_texture(uint32_t texture){(void)void_com_host(texture);return modern_texture;}
typedef void (*void_fn)(void);
static int missing,fail_refresh,refreshes,units=1500,is_title;
static unsigned layouts;
static uint32_t viewport_scratch;
static struct { uint32_t screen; } viewport;
static uint32_t void_galloc(uint32_t n){assert(n==16);return 0xA1000;}
static float canvas=556.52f,last_font;
static int void_vm_readable(uint32_t a,uint32_t n){return a>255&&(uint64_t)a+n<=sizeof memory;}
static int void_vm_writable(uint32_t a,uint32_t n){return void_vm_readable(a,n);}
static uint32_t scale_read32(uint32_t a){return void_vm_readable(a,4)?MEM32(a):0;}
static uint32_t scale_placement(uint32_t w){return scale_read32(w+0x140);}
static void dummy(void){}
static void_fn void_dispatch_find(uint32_t a){return missing||!a?NULL:dummy;}
static void fixture_title_build(uint32_t cml){
 float percent=768.f/MEMF(VY);
 float factor=floorf(32*fminf(MEMF(PX)/MEMF(VX),MEMF(PY)/MEMF(VY)))/22.f;
 last_font=percent;
 uint32_t text=0x71000,head=0x72000,node=0x73000,run=0x74000,table=0x75000,quad=0x76000;
 MEM32(cml+0x20)=text;MEM32(text+0x40)=head;MEM32(head)=node;MEM32(node)=head;MEM32(node+0xC)=run;
 MEM32(run)=table;MEM32(table+0x28)=0x75100;MEM32(0x75100)=0xC344418D;
 MEM32(table+0x2C)=0x75110;MEM32(0x75110)=0xC34C418D;
 MEM32(table+0x38)=0x75120;MEM32(0x75120)=0xC354418D;
 MEMF(run+0x54)=0;MEMF(run+0x58)=0;
 MEM32(run+0x60)=quad;MEM32(run+0x64)=quad+36*(sizeof title_rects/sizeof *title_rects);
 MEM32(run+0x70)=MEM32(run+0x74)=0;
 MEM32(run+0x80)=0x77000;MEM32(0x77014)=0x78000;
 float advance=0;
 for(unsigned i=0;i<sizeof title_rects/sizeof *title_rects;++i,quad+=36){
  const int *r=title_rects[i];advance+=r[4]*factor;
  MEMF(quad)=advance;MEMF(quad+4)=0;MEMF(quad+8)=(r[2]-r[0])*factor;MEMF(quad+12)=(r[3]-r[1])*factor;
  for(int j=0;j<4;++j)MEMF(quad+16+j*4)=(float)r[j];
  advance+=r[5]*factor;
 }
 MEM32(cml+0xC)=(uint32_t)floorf(advance+4*factor+.5f);
 MEM32(cml+0x10)=(uint32_t)floorf(26.f*factor+.5f);
}
/* Independent native Layout model: write the live box, cached parent and every
   descendant. The production hook must call Layout, not just move the art. */
static void fixture_layout(uint32_t self,const float rect[4]){
 uint32_t p=scale_placement(self);float xy[2];
 memcpy(GPTR(self+0xDC),rect,16);
 for(unsigned a=0;a<2;++a){
  uint32_t mode=MEM32(p+(a?0x94:0x9C));
  float span=rect[a+2]-rect[a],size=MEMF(p+0xA4+4*a),pos=MEMF(p+0x88+4*a);
  xy[a]=rect[a]+(mode==1?truncf((span-truncf(size))*.5f)+pos:
      mode==2?span-size+pos:mode==3?MEMF(p+0xB0+4*a):pos);
  MEMF(self+0x64+4*a)=xy[a];
 }
 float child_rect[4]={xy[0],xy[1],xy[0]+MEMF(p+0xA4),xy[1]+MEMF(p+0xA8)};
 for(uint32_t at=MEM32(self+0xA4);at&&at<MEM32(self+0xA8);at+=4)
  fixture_layout(MEM32(at),child_rect);
}
static uint32_t void_call_guest_this(uint32_t a,uint32_t self,int n,const uint32_t*args){
 if(a==0x5678){assert(n==1&&args);++layouts;fixture_layout(self,(const float*)GPTR(*args));return 0;}
 assert(!n&&!args);
 if(a==0x1234)return self+0xC;
 assert(a==REFRESH);++refreshes;
 uint32_t p=scale_placement(self),cml=MEM32(self+0x118);
 assert(MEMF(self+0x84)==.75f&&MEMF(self+0x88)==.5f);
 if(self==0x14000&&is_title){
  fixture_title_build(cml);
 }
 if(self==0x14000&&!is_title){
  float fx=MEMF(PX)/MEMF(VX),fy=MEMF(PY)/MEMF(VY);
  float width=MEMF(p+0xA4)*fx;
  float lines=ceilf(units*8.f*fx/width);
  last_font=canvas/MEMF(VY);
  MEM32(cml+0xC)=(uint32_t)ceilf(fminf(width,units*8.f*fx));
  MEM32(cml+0x10)=(uint32_t)ceilf((lines*18.f+44.f)*fy);
  assert(MEM8(MEM32(self+0x100)+0xF8)==0);
 }
 if(fail_refresh)MEM32(self+0x140)=0;
 return 0;
}
/* COM_LOOKUP */
/* ACTUAL */
static void near(float a,float b){if(fabsf(a-b)>=.05f)fprintf(stderr,"near: %.6f != %.6f\n",a,b);assert(fabsf(a-b)<.05f);}
static void window(uint32_t w,uint32_t p,const char*name,float x,float y,float width,float height){
 MEM32(w)=w+0x300;MEM32(w+0x304)=REFRESH;MEM32(w+0x140)=p;
 MEM32(w+0x324)=0x5678;
 MEMF(p+0x88)=x;MEMF(p+0x8C)=y;
 MEM8(p+0x70)=1;MEMF(p+0xA4)=width;MEMF(p+0xA8)=height;
 MEMF(w+0x64)=x;MEMF(w+0x68)=y;
 MEMF(w+0x84)=.75f;MEMF(w+0x88)=.5f;
 uint32_t name_at=p+0x200;memcpy(GPTR(name_at),name,strlen(name));
 MEM32(p+0x58)=name_at;MEM32(p+0x5C)=name_at+(uint32_t)strlen(name);
 uint32_t cml=w+0x400;MEM32(w+0x118)=cml;MEM32(cml)=w+0x500;MEM32(w+0x534)=0x1234;
 MEM32(w+0x100)=w+0x600;MEM8(w+0x6F8)=1;
 MEM32(w+0x10C)=w+0x700;MEM32(w+0x110)=w+0x704;MEM32(w+0x700)=1;
}
static void setup(void);
static void scenario_setup(float height){
 canvas=height;setup();is_title=1;
 MEMF(VX)=height==768?1707.f:1595.327148f;MEMF(VY)=height;MEMF(PX)=600;MEMF(PY)=270;
 MEMF(0x200A4)=MEMF(0x210A4)=MEMF(VX);MEMF(0x200A8)=768;MEMF(0x11068)=0;
 window(0x12000,0x22000,"",367,4,981,716);
 window(0x13000,0x23000,"",404,93,630,577);
 window(0x14000,0x24000,"",405,49,630,39);
 for(uint32_t w=0x12000;w<=0x14000;w+=0x1000){
  uint32_t p=scale_placement(w);MEM32(w+0x28)=0x11000;
  MEM32(p+0x9C)=MEM32(p+0x94)=1;
  MEMF(p+0x88)-=truncf((1707.f-MEMF(p+0xA4))*.5f);
  MEMF(p+0x8C)-=truncf((768.f-MEMF(p+0xA8))*.5f);
 }
 if(height<768){MEMF(0x12064)=311;MEMF(0x12068)=0;MEMF(0x13064)=348;MEMF(0x13068)=68;}
 fixture_title_build(0x14400);
 MEMF(0x1411C)=123.25f;MEMF(0x14120)=456.5f;
}
static void setup(void){
 memset(memory,0,sizeof memory);MEMF(VX)=1236.71f;MEMF(VY)=canvas;MEMF(PX)=2400;MEMF(PY)=1080;
 title_storage[0]=0xA0000;memcpy(GPTR(title_storage[0]),title_atlas,sizeof title_atlas);
 title_texture=(h5r_texture){{&texture_class,0x78000,1,NULL},title_storage,TITLE_ATLAS_W,TITLE_ATLAS_H,0x33545844u,{NULL}};
 old_title_texture=(d3d_texture){{&texture_class,0x78000,1,NULL},title_storage,TITLE_ATLAS_W,TITLE_ATLAS_H,0x33545844u,NULL};
 window(0x10000,0x20000,"root",0,0,1236.71f,canvas);
 window(0x11000,0x21000,"Main",0,(canvas-768)*.5f,1024,768);
 MEM32(0x100A4)=0x60000;MEM32(0x100A8)=0x60004;MEM32(0x60000)=0x11000;
 MEM32(0x110A4)=0x60100;MEM32(0x110A8)=0x6010C;
 MEM32(0x60100)=0x12000;MEM32(0x60104)=0x13000;MEM32(0x60108)=0x14000;
 window(0x12000,0x22000,"",25,canvas-92,971,39);
 window(0x13000,0x23000,"Logo",0,0,320,canvas-313);
 window(0x14000,0x24000,"MapDesc",27,400,970,260);
 MEM32(0x1440C)=1800;MEM32(0x14410)=800;
}
static void fitted(void){
 float sz[2];assert(scale_text_extent(0x14000,sz));
 assert(MEMF(0x14068)>=0&&MEMF(0x14068)+sz[1]<=MEMF(0x12068)-7.99f);
 near(MEMF(0x240A4),970);near(MEMF(0x240A8),260);
 near(MEMF(VX),1236.71f);near(MEMF(VY),canvas);
 assert(MEM8(0x146F8)==1);near(MEMF(0x14084),.75f);near(MEMF(0x14088),.5f);
 near(MEMF(0x1411C),MEMF(PX)/MEMF(VX));near(MEMF(0x14120),MEMF(PY)/MEMF(VY));
}
int main(void){
 fixture_log("");
 /* BAR */
 setup();loading_fit_text(0x10000,canvas);fitted();
 assert(last_font<1&&last_font>.4f);float fitted_font=last_font;
 int before=refreshes;for(int i=0;i<32;++i)loading_fit_text(0x10000,canvas);
 assert(refreshes==before); /* retained text must not animate/rebuild */
 /* Prove the next whole percent cannot fit in the reserved reading area. */
 float room=MEMF(0x12068)-8-(MEMF(0x13068)+MEMF(0x230A8)+8),sz[2];
 int next=(int)lroundf(fitted_font*100)+1;
 assert(scale_build_text(0x14000,0x24000,next,MEMF(0x240A4)));assert(scale_text_extent(0x14000,sz));assert(sz[1]>room);
 /* Changed/short text restores native font, long substitutions re-fit. */
 units=80;MEM32(0x14700)=2;loading_fit_text(0x10000,canvas);fitted();near(last_font,1);
 units=2300;MEM32(0x14700)=3;loading_fit_text(0x10000,canvas);fitted();assert(last_font<1);
 canvas=768;setup();units=700;loading_fit_text(0x10000,canvas);fitted();near(last_font,1);
 /* Malformed lists, absent CML/methods, and callbacks replacing placement. */
 setup();MEM32(0x110A8)=0x60101;before=refreshes;loading_fit_text(0x10000,canvas);assert(refreshes==before);
 setup();missing=1;loading_fit_text(0x10000,canvas);missing=0;
 fail_refresh=1;loading_fit_text(0x10000,canvas);fail_refresh=0;
 near(MEMF(VY),canvas);near(MEMF(0x240A4),970);assert(MEM8(0x146F8)==1);
 /* Keep the native CML and restore geometry from the descriptors each frame. */
 for(int i=0;i<2;++i){
  scale_percent=i?200:100;scenario_setup(i?717.757019f:768.f);
  float native_font=last_font;uint32_t cml=MEM32(0x14118);
  before=refreshes;scale_scenario_title(0x10000);assert(scale_text_extent(0x14000,sz));
  near(MEMF(0x14064)+sz[0]*.5f,(i?348.f:404.f)+315);
  assert(refreshes==before&&MEM32(0x14118)==cml);near(last_font,native_font);
  near(MEMF(0x1411C),123.25f);near(MEMF(0x14120),456.5f);
  if(i){
   near(MEMF(0x13068),97);assert(MEMF(0x14068)>=56&&MEMF(0x14068)+sz[1]<=95.01f);
  }else{near(MEMF(0x13068),93);near(MEMF(0x14068),52.511111f);}
  unsigned placed=layouts;scale_scenario_title(0x10000);assert(layouts==placed&&refreshes==before);
 }

 puts("PASS measured title centring; long/native/changed loading text; optimal percent; retained frame; fade/canvas/wrap/autoheight restoration and malformed input");
}
'''


PROBE = PROBE.replace('/* COM_LOOKUP */', function((ROOT / 'android/host/com.c').read_text(), 'void *void_com_host('))

def title_helpers(source):
    # Include any reintroduced atlas path so the dead-COM regression exercises it.
    return (INK_TYPES + 'static int scale_text_refresh(uint32_t window, uint32_t placement);\n'
            'static int scale_named(uint32_t placement, const char *name);\n' +
            '\n'.join(function(source, name) for name in INK_HELPERS if name in source) +
            '\n'.join(function(source, name) for name in (
                'static float scale_native_position(', 'static float scale_clamp(',
                'static int scale_centred_on_full(', 'static float scale_anchor_shift(',
                'static int scale_rect(', 'static float scale_size(', 'static void scale_place(',
                'static int scale_scenario_position(')))


class ScaleTextFitTest(unittest.TestCase):
    def test_native_ink_layout_and_parchment_profile_all_editions(self):
        import pefile
        import capstone
        from PIL import Image
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                art = Image.open(io.BytesIO(port_ui.source_resource(game_directory(edition),
                    'UI/CustomGameCreate/Background.(Texture).dds', edition)[0]))
                frame = ET.fromstring(port_ui.source_resource(game_directory(edition),
                    'UI/CustomGameCreate/LeftBg.(WindowSimple).xdb', edition)[0])
                self.assertEqual(frame.findtext('Priority'), '-50')
                self.assertEqual([frame.findtext('Placement/Size/First/'+a) for a in ('x', 'y')], ['630', '577'])
                shared = ET.fromstring(port_ui.source_resource(game_directory(edition),
                    'UI/CustomGameCreate/LeftBg.(WindowSimpleShared).xdb', edition)[0])
                self.assertEqual(len(shared.find('Children')), 0)
                self.assertEqual(len(shared.find('Foreground')), 0)
                self.assertFalse(shared.find('Foreground').attrib)
                edge = max(next(y for y in range(90) if art.getpixel((x, y))[3] > 240)
                           for x in range(200, 506))
                self.assertEqual(edge, 54)
                with pefile.PE(str(generated_root(edition) / 'input/H5_Game.exe')) as pe:
                    base = pe.OPTIONAL_HEADER.ImageBase
                    data = pe.get_memory_mapped_image()
                    section = next(s for s in pe.sections if s.Name.startswith(b'.text'))
                    getter = section.get_data().index(bytes.fromhex('8d414cc3')) + section.VirtualAddress + base
                    rdata = next(s for s in pe.sections if s.Name.startswith(b'.rdata'))
                    candidates, offset = [], 0
                    while True:
                        offset = rdata.get_data().find(struct.pack('<I', getter), offset)
                        if offset < 0:
                            break
                        table = rdata.VirtualAddress + offset - 0x2C
                        offset += 1
                        methods = struct.unpack_from('<18I', data, table)
                        if data[methods[10]-base:methods[10]-base+4] == bytes.fromhex('8d4144c3'):
                            candidates.append((table, methods))
                    self.assertEqual(len(candidates), 1)
                    table, methods = candidates[0]
                    col = struct.unpack_from('<I', data, table-4)[0] - base
                    td = struct.unpack_from('<I', data, col+12)[0] - base + 8
                    self.assertEqual(data[td:data.index(b'\0', td)], b'.?AVCMLTextObject@@')
                    for slot, instruction in ((10, '8d4144c3'), (11, '8d414cc3'), (14, '8d4154c3')):
                        self.assertEqual(data[methods[slot]-base:methods[slot]-base+4], bytes.fromhex(instruction))
                    decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
                    draw = '\n'.join(i.op_str for i in decoder.disasm(pe.get_data(methods[16]-base, 0x79), methods[16]))
                    for field in ('0x54', '0x58', '0x60', '0x70', '0x80'):
                        self.assertIn('[esi + ' + field + ']', draw)
                    setter = pe.get_data(methods[15]-base, 18)
                    self.assertEqual(setter, bytes.fromhex('8b4424048b108951548b4004894158c20400'))

    def test_file_texture_slot_is_engine_wrapper_all_editions(self):
        """fx28 mistook a native texture interface for a host COM header."""
        import capstone
        import pefile
        decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                mapping = port_patches.load_contract(edition).get('addresses', {})
                loader = int(mapping.get('00A9DF80', '00A9DF80'), 16)
                with pefile.PE(str(generated_root(edition) / 'input/H5_Game.exe')) as pe:
                    base = pe.OPTIONAL_HEADER.ImageBase
                    instructions = list(decoder.disasm(pe.get_data(loader-base, 96), loader))
                    field = next(i for i, op in enumerate(instructions)
                                 if op.mnemonic == 'mov' and op.op_str == 'ecx, dword ptr [esi + 0x14]')
                    call = next(op for op in instructions[field:] if op.mnemonic == 'call')
                    target = int(call.op_str, 16)
                    body = list(decoder.disasm(pe.get_data(target-base, 18), target))
                    # The engine uses +4 as a vbtable pointer and reads its offset.
                    # A host COM header instead stores a small registry index at +4.
                    operands = [op.op_str for op in body]
                    self.assertIn('eax, dword ptr [ecx + 4]', operands)
                    self.assertIn('edx, dword ptr [eax + 4]', operands)
                    self.assertIn('eax, [edx + ecx + 4]', operands)

    def test_actual_helpers_all_editions(self):
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                path = ROOT / 'android/host/touch_scale.c'
                if edition != 'toe':
                    path, _ = port_patches.adapt_host_source(path, ROOT / 'build/tests' / ('text-fit-' + edition), edition)
                text = path.read_text(encoding='utf8')
                code = title_helpers(text) + '\n'.join(function(text, name) for name in (
                    'static int scale_named(', 'static int scale_has_text(',
                    'static uint32_t scale_text_child(', 'static int scale_text_extent(',
                    'static int scale_text_refresh(', 'static void scale_scenario_title(uint32_t root)\n',
                    'static int scale_build_text(', 'static void loading_fit_text('))
                probe = PROBE
                if edition != 'toe':
                    code += '\ntypedef struct { uint32_t placement; float native, written; } loading_shift;\n'
                    code += function(text, 'static void loading_shift_y(') + function(text, 'static void loading_fit_bar(')
                    probe = probe.replace('/* BAR */', r'''
 const float heights[]={768.f,635.f,556.52f,768.f};
 for(unsigned i=0;i<4;++i){
  canvas=heights[i];setup();MEMF(0x2208C)=676.f;
  loading_fit_bar(0x10000,canvas,0);
  near(MEMF(0x2208C)+(canvas-768.f)*.5f,canvas-92.f);
  float retained=MEMF(0x2208C);loading_fit_bar(0x10000,canvas,0);near(MEMF(0x2208C),retained);
 }
 canvas=556.52f;
''')
                maps = port_patches.load_contract(edition).get('addresses', {})
                definitions = '\n'.join('#define '+key+' 0x'+maps.get(va, va)+'u' for key, va in {
                    'REFRESH': '00B95AC0', 'VX': '00F74BE0', 'VY': '00F74BE4',
                    'PX': '00F74BF0', 'PY': '00F74BF4'}.items())
                headers = {'title_atlas.h': title_atlas_fixture(edition)}
                compile_probe('scale-text-fit-' + edition, definitions + '\n' + probe.replace('/* ACTUAL */', code), headers)
                if edition == 'toe':
                    for label, name, replacement in (
                        ('overflow', 'static void loading_fit_text(', 'static void loading_fit_text(uint32_t r,float h){(void)r;(void)h;}'),
                        ('left-title', 'static void scale_scenario_title(uint32_t root)\n', 'static void scale_scenario_title(uint32_t r){(void)r;}')):
                        negative = code.replace(function(code, name), replacement)
                        with self.assertRaisesRegex(AssertionError, 'Assertion failed'):
                            compile_probe('scale-text-fit-reject-' + label, definitions + '\n' + PROBE.replace('/* ACTUAL */', negative), headers)

    def test_original_resource_and_generated_abi(self):
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                game = game_directory(edition)
                title = ET.fromstring(port_ui.source_resource(game, 'UI/CustomGameCreate/SelectScenario.(WindowTextView).xdb', edition)[0])
                self.assertEqual(title.findtext('Name') or '', '')
                self.assertEqual([title.findtext('Placement/Size/First/'+a) for a in ('x', 'y')], ['630', '39'])
                self.assertEqual(title.findtext('ResizeOnTextSet'), 'false')
                desc = ET.fromstring(port_ui.source_resource(game, 'UI/pwlscreen/MapDesc.(WindowTextView).xdb', edition)[0])
                self.assertEqual(desc.findtext('ResizeOnTextSet'), 'true')
                mapping = port_patches.load_contract(edition).get('addresses', {})
                body = generated_body(edition, int(mapping.get('00B95AC0', '00B95AC0'), 16))
                for token in ('esi + 0x118', 'MEM8(ecx + 0xF8)', 'MEM32(edx + 0x34)', 'MEM32(eax + 0x4)'):
                    self.assertIn(token, body)

    def test_scenario_mapping_is_original_primary_rtti_vtable(self):
        import pefile
        for edition, expected in (('toe', 0xE3E5C4), ('vanilla', 0xE1CE74), ('hof', 0xDF1CF0)):
            with self.subTest(edition=edition):
                image = pefile.PE(str(next((generated_root(edition) / 'input').glob('*.exe'))))
                data = image.get_memory_mapped_image(); base = image.OPTIONAL_HEADER.ImageBase
                col = struct.unpack_from('<I', data, expected-base-4)[0]
                signature, offset, _, td = struct.unpack_from('<4I', data, col-base)
                self.assertEqual((signature, offset), (0, 0))
                start = td-base+8
                self.assertEqual(data[start:data.index(b'\0', start)], b'.?AVCCustomGameCreateScreen@NUI@@')
                contract = port_patches.load_contract(edition)
                if edition != 'toe':
                    self.assertEqual(int(contract['addresses']['00E3E5C4'], 16), expected)
                    self.assertIn('00E3E5C4', contract['reference_addresses']['android/host/touch_scale.c'])
        source = (ROOT / 'android/host/touch_scale.c').read_text()
        self.assertIn('owner->type == 0x00E3E5C4u && scale_draw_live', function(source, 'static void scale_draw_in_canvas('))


if __name__ == '__main__':
    unittest.main()
