"""Duel owner, fx27 title fallback and fx29 first-frame dead-atlas regressions."""
import io
import re
import struct
import unittest

import test_duel_camera as duel_fixture
import test_scale_text_fit as text_fixture
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe
import port_patches


TITLE = r'''
int main(void){
 for(modern_texture=0;modern_texture<2;++modern_texture){
  for(unsigned state=0;state<5;++state){
   setup();is_title=1;canvas=717.757019f;scale_percent=200;
   MEMF(VX)=1595.327148f;MEMF(VY)=canvas;MEMF(PX)=600;MEMF(PY)=270;
   window(0x12000,0x22000,"",311,0,981,716);
   window(0x13000,0x23000,"",348,68,630,577);
   window(0x14000,0x24000,"",531.385498f,30.782970f,630,39);
   MEM32(0x110A8)=0x60110;MEM32(0x6010C)=0x16000;
   window(0x16000,0x26000,"RMGFilterBtn",469,81,28,25);
   fixture_title_build(0x14400);
   /* Reachable glyph runs but no registered COM atlas. Both a cleared
      release header and readable stale/non-COM headers passed fx28's guard.
      The nonzero vtable case also defeats a vtable-only proposed repair. */
   MEM32(0x78000)=state>=2?0x79000:0;
   MEM32(0x78004)=state==4?0x7A000:(state&1?1:0);
   MEM32(0x79000)=REFRESH;
   MEM32(0x7A004)=0x20; /* Engine vbtable, not a COM object-table index. */
   assert(void_vm_readable(0x78000,8));assert(!objects[1]);
   float size[2];int before=refreshes;
   scale_scenario_title(0x10000);assert(scale_text_extent(0x14000,size));
   assert(refreshes>before&&refreshes<=before+10);
   assert(MEMF(0x14068)>=56&&MEMF(0x14068)+size[1]<=66.01f);
   near(MEMF(0x14064)+size[0]*.5f,348+315);
   assert(last_font<1); /* Explicitly accept the proven fx27 fallback. */
   near(MEMF(0x13068),68);near(MEMF(0x16068),81);
   near(MEMF(0x230A8),577);near(MEMF(0x240A4),630);near(MEMF(0x240A8),39);
   near(MEMF(VX),1595.327148f);near(MEMF(VY),canvas);
   near(MEMF(0x1411C),600);near(MEMF(0x14120),270);
   assert(MEMF(0x14084)==.75f&&MEMF(0x14088)==.5f);
   float fitted_x=MEMF(0x14064),fitted_y=MEMF(0x14068);
   before=refreshes;
   for(int i=0;i<32;++i)scale_scenario_title(0x10000);
   assert(refreshes==before);near(MEMF(0x14064),fitted_x);near(MEMF(0x14068),fitted_y);
   /* A replaced CML must refit without inspecting its dead COM atlas. */
   MEM32(0x14118)=0x15000;MEM32(0x15000)=0x14500;fixture_title_build(0x15000);
   before=refreshes;scale_scenario_title(0x10000);assert(refreshes>before);
   near(MEMF(0x14064),fitted_x);near(MEMF(0x14068),fitted_y);
   /* UI100 restores the original font and Y52.511111 rule. */
   scale_percent=100;canvas=768;MEMF(VX)=1707;MEMF(VY)=768;
   MEMF(0x12064)=367;MEMF(0x12068)=4;MEMF(0x13064)=404;MEMF(0x13068)=93;
   scale_scenario_title(0x10000);assert(scale_text_extent(0x14000,size));
   near(last_font,1);near(MEMF(0x14068),52.511111f);
   near(MEMF(0x14064)+size[0]*.5f,404+315);near(MEMF(0x13068),93);
   assert(!objects[1]);
  }
 }
 puts("PASS UI200 dead/stale/non-COM atlas headers: no COM lookup; fx27 fit, cache, CML replacement, native UI100 reset and unchanged decoration");
 return 0;
}
'''



class Fx27DeviceFixTests(unittest.TestCase):
    def test_title_draw_scope_preserves_native_registers_all_editions(self):
        stubs = r'''
typedef struct {uint32_t gp[8],flags;double fp[8];} void_regs;
static void_regs machine,draw_input,draw_output;
#define g_esp machine.gp[4]
static void void_regs_save(void_regs *r){*r=machine;}
static void void_regs_load(const void_regs *r){machine=*r;}
typedef struct {uint32_t root,type;unsigned prepared_epoch;int ready;struct{uint32_t window,widget;}modal;}scale_layer;
static unsigned drawing_layer,preparing_layer,canvas_epoch=1;
static int scale_layer_live(const scale_layer *layer){(void)layer;return 1;}
static int scale_prepare_layer(scale_layer *layer){(void)layer;machine.flags^=123;return 1;}
static uint32_t scale_modal_widget(uint32_t root){(void)root;return 0;}
static void scale_cinematic_text(uint32_t w,unsigned d,unsigned *r){(void)w;(void)d;(void)r;assert(0);}
static void scale_touch_tooltip(uint32_t root,float w,float h){(void)root;(void)w;(void)h;machine.flags^=789;}
static void scale_resource_text(uint32_t w,unsigned d,unsigned *r,int inside){(void)w;(void)d;(void)r;(void)inside;machine.flags^=456;}
'''
        main = r'''
static void draw(void){
 assert(!memcmp(&machine,&draw_input,sizeof machine));
 assert(MEMF(0x13068)==68);
 assert(MEMF(0x230A8)==577&&MEMF(0x16068)==81);
 assert(MEMF(VX)==1595.327148f&&MEMF(VY)==717.757019f);
 machine.gp[0]=0x12345678;machine.flags=0x246;machine.fp[2]=1.25;g_esp+=8;
 draw_output=machine;
}
int main(void){
 setup();is_title=1;scale_percent=200;
 MEMF(VX)=1707;MEMF(VY)=768;MEMF(PX)=600;MEMF(PY)=270;
 window(0x12000,0x22000,"",311,0,981,716);
 window(0x13000,0x23000,"",348,68,630,577);
 window(0x14000,0x24000,"",139,49,630,39);
 MEM32(0x110A8)=0x60110;MEM32(0x6010C)=0x16000;
 window(0x16000,0x26000,"RMGFilterBtn",469,81,28,25);
 fixture_title_build(0x14400);
 for(unsigned i=0;i<sizeof machine;++i)((unsigned char*)&machine)[i]=(unsigned char)(i*13+7);
 draw_input=machine;
 scale_layer owner={0};owner.root=0x100F8;owner.type=SCENARIO;
 scale_draw_in_canvas(draw,1595.327148f,717.757019f,0x10000,&owner,NULL);
 assert(!memcmp(&machine,&draw_output,sizeof machine));
 near(MEMF(0x13068),68);near(MEMF(0x230A8),577);near(MEMF(0x16068),81);
 near(MEMF(VX),1707);near(MEMF(VY),768);assert(!drawing_layer&&!preparing_layer);
 puts("PASS actual scenario draw: fx27 border retained; native draw GP/flags/FP/RET state, canvas and controls preserved");
}
'''
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                path, _ = port_patches.adapt_host_source(ROOT / 'android/host/touch_scale.c',
                    ROOT / 'build/tests' / ('fx28-draw-' + edition), edition)
                source = path.read_text()
                names = ('static int scale_named(', 'static uint32_t scale_text_child(',
                    'static int scale_text_extent(', 'static int scale_text_refresh(',
                    'static void scale_scenario_title(uint32_t root)\n', 'static int scale_draw_live(',
                    'static void scale_draw_in_canvas(')
                actual = text_fixture.title_helpers(source) + '\n'.join(function(source, name) for name in names)
                probe = text_fixture.PROBE.split('int main(void){', 1)[0] + main
                probe = probe.replace('typedef void (*void_fn)(void);', 'typedef void (*void_fn)(void);\n' + stubs)
                probe = probe.replace('assert(a==REFRESH);++refreshes;',
                    'assert(a==REFRESH);++refreshes;machine.gp[0]^=123;machine.fp[2]=4.5;g_esp+=16;')
                maps = port_patches.load_contract(edition).get('addresses', {})
                definitions = '\n'.join('#define '+key+' 0x'+maps.get(va, va)+'u' for key, va in {
                    'REFRESH': '00B95AC0', 'VX': '00F74BE0', 'VY': '00F74BE4',
                    'PX': '00F74BF0', 'PY': '00F74BF4', 'SCENARIO': '00E3E5C4'}.items())
                compile_probe('fx28-draw-' + edition, definitions+'\n'+probe.replace('/* ACTUAL */', actual),
                    {'title_atlas.h': text_fixture.title_atlas_fixture(edition)})

    # fx30 (2026-12-13): the UI200 title shrink was removed by owner decision;
    # tests/test_scenario_title_body.py covers the native title with the body moved down.

    def camera_fixture(self, edition):
        harness, source = duel_fixture.DuelCameraTests().fixture(edition)
        # Native handler's this is CDuelGame, not CDuelInterface. The original
        # fixture collapsed these two distinct objects and could not catch dc26.
        harness = harness.replace('MEM32(iface+0x10)=combat;',
            'MEM32(iface+0x10)=0xA4000;MEM32(0xA4010)=combat;')
        harness = harness.replace('MEM32(iface+0x10)=combat+4;', 'MEM32(0xA4010)=combat+4;')
        return harness, source

    def test_actual_duel_chain_all_scales_both_sides_all_editions(self):
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                harness, source = self.camera_fixture(edition)
                compile_probe('fx27-duel-' + edition, harness, {'actual.h': source}, extra_flags=('/O2',))

    def test_destination_replaced_before_first_present_all_editions(self):
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                harness, source = self.camera_fixture(edition)
                harness = harness.replace('memcpy(GPTR(camera+0x70),pose,sizeof pose);capture_projection(camera,1);', '''
    /* A second native initialization changes the endpoint on the same army. */
    pose[6]=501;memcpy(GPTR(hand+0x118),pose,sizeof pose);
    capture_projection(camera,1);assert(framing.duel_pose[6]==501);
    assert(void_touch_combat_unfitted(0));
    memcpy(GPTR(camera+0x70),pose,sizeof pose);capture_projection(camera,1);''', 1)
                compile_probe('fx27-destination-' + edition, harness, {'actual.h': source}, extra_flags=('/O2',))

    def test_collapsed_owner_regression_is_rejected(self):
        harness, source = self.camera_fixture('toe')
        wrong = source.replace('MEM32(game + 0x10) == combat', 'game == combat')
        self.assertNotEqual(source, wrong)
        with self.assertRaisesRegex(AssertionError, 'framing.duel'):
            compile_probe('fx27-owner-negative', harness, {'actual.h': wrong}, extra_flags=('/O2',))

    def test_slow_unfitted_entry_survives_canvas_resize_all_editions(self):
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                harness, source = self.camera_fixture(edition)
                harness = harness.replace('static uint64_t void_monotonic_ns(void) {return 0;}',
                    'static uint64_t fixture_now; static uint64_t void_monotonic_ns(void) {return fixture_now;}')
                before, after = harness.split('for(int i=0;i<8;i++)assert(void_touch_combat_unfitted(0));', 1)
                harness = before + '''
    (void)hud;
    fixture_now=1000000000ull;assert(void_touch_combat_unfitted(0));
    for(int i=0;i<4;i++){
      fixture_now+=1000000000ull;
      void_touch_combat_frame(screen,height*2.22265625f,height-1-i,height-1-i,0,0);
      assert(void_touch_combat_unfitted(0));
    }
    fixture_now=6000000000ull;assert(void_touch_combat_unfitted(0));
    assert(!framing.presented);
    ''' + 'duel_pose_projection=0;' + after.split('duel_pose_projection=0;', 1)[1]
                compile_probe('fx27-timeout-' + edition, harness, {'actual.h': source}, extra_flags=('/O2',))

    def test_original_art_and_duel_owner_instructions(self):
        import pefile
        from test_legacy_ui import generated_body
        from editions import game_directory
        from port_ui import source_resource
        from PIL import Image
        for edition, game_update in (('toe', 0x8274E0), ('vanilla', 0x7B8440), ('hof', 0x79F0A0)):
            with self.subTest(edition=edition):
                texture = Image.open(io.BytesIO(source_resource(game_directory(edition),
                    'UI/CustomGameCreate/Background.(Texture).dds', edition)[0]))
                edge = max(next(y for y in range(90) if texture.getpixel((x, y))[3] > 240)
                           for x in range(200, 506))
                self.assertEqual(edge, 54)
                mapping = port_patches.load_contract(edition).get('addresses', {})
                folder = ROOT/'generated'/('' if edition == 'toe' else edition)
                with pefile.PE(str(folder/'input/H5_Game.exe')) as pe:
                    table = int(mapping.get('00E48A8C', '00E48A8C'), 16)
                    update = struct.unpack('<I', pe.get_data(table-pe.OPTIONAL_HEADER.ImageBase+4, 4))[0]
                    rdata = next(s.get_data() for s in pe.sections if s.Name.startswith(b'.rdata'))
                    refresh = struct.pack('<I', int(mapping.get('00B95AC0', '00B95AC0'), 16))
                    self.assertEqual(rdata.count(refresh), 1)
                    layout = struct.unpack_from('<I', rdata, rdata.index(refresh)+0x20)[0]
                layout_body = generated_body(edition, layout)
                for field in ('0x11C', '0x120'):
                    self.assertIn(f'MEM32(esi + {field}) =', layout_body)
                for address in ('00F74BF0', '00F74BF4'):
                    physical = int(mapping.get(address, address), 16)
                    self.assertIn(f'MEM32(0x{physical:X})', layout_body)
                body = generated_body(edition, update)
                self.assertIn('eax = MEM32(esi + 0x10);', body)
                self.assertIn('ecx = eax;', body)
                self.assertIn(f'RECOMP_CALL(sub_{game_update:08X})', body)
                game_body = generated_body(edition, game_update)
                self.assertIn('edi = ecx;', game_body)
                self.assertIn('eax = MEM32(edi + 0x10);', game_body)
                slot = '0xB4' if edition == 'vanilla' else '0x84'
                self.assertIn(f'RECOMP_ICALL(MEM32(eax + {slot}))', game_body)


if __name__ == '__main__':
    unittest.main()
