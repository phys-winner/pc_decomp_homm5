"""Native scenario title and complete interactive body, with all-edition layouts."""
import unittest
import posixpath
import struct
import xml.etree.ElementTree as ET

import test_scale_text_fit as text_fixture
from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe
import port_patches
import port_ui
from editions import game_directory
from editions import generated_root


DRAW_STUBS = r'''
typedef struct {uint32_t gp[8],flags;double fp[8];} void_regs;
static void_regs machine,draw_input,draw_output;
#define g_esp machine.gp[4]
static void void_regs_save(void_regs *r){*r=machine;}
static void void_regs_load(const void_regs *r){machine=*r;}
typedef struct {uint32_t root,type;unsigned prepared_epoch;int ready;struct{uint32_t window,widget;}modal;}scale_layer;
static unsigned drawing_layer,preparing_layer,canvas_epoch=1;
static int scale_layer_live(const scale_layer *layer){(void)layer;return 1;}
static int scale_prepare_layer(const scale_layer *layer){(void)layer;machine.flags^=123;return 1;}
static uint32_t scale_modal_widget(uint32_t root){(void)root;return 0;}
static void scale_cinematic_text(uint32_t w,unsigned d,unsigned *r){(void)w;(void)d;(void)r;assert(0);}
static void scale_touch_tooltip(uint32_t root,float w,float h){(void)root;(void)w;(void)h;machine.flags^=789;}
static void scale_resource_text(uint32_t w,unsigned d,unsigned *r,int inside){(void)w;(void)d;(void)r;(void)inside;machine.flags^=456;}
'''


def rows_header(edition):
    # Native UI100 coordinates from dc29's live Main tree (2400x1080).
    # Legacy widescreen uses the ToE anchor policy with each edition's own sizes.
    rows = [
        ('RightBg.(WindowSimple).xdb', '', 1039, 93, False),
        ('/UI/MPCreate/MapInfo.(WindowSimple).xdb', 'mapinfo', 413, 413, False),
        ('MapsPanel.(WindowSimple).xdb', '', 414, 107, False),
        ('MenuPanel.(WindowSimple).xdb', 'MenuPanel', 1372, None, True),
        ('OptionsPanel.(WindowSimple).xdb', 'OptionsPanel', 1050, 97, False),
        ('MPFilterView.(WindowTextView).xdb', '', 752, 108, False),
        ('MPFilter.(WindowMSButton).xdb', 'MPFilterBtn', 719, 106, False),
    ]
    if edition != 'vanilla':
        rows += [
            ('RMGFilterView.(WindowTextView).xdb', 'RMGFilterView', 558, 108, False),
            ('RMGFilter.(WindowMSButton).xdb', 'RMGFilterBtn', 525, 106, False),
        ]
    children = ET.fromstring(port_ui.source_resource(game_directory(edition),
        'UI/CustomGameCreate/Main.(WindowSimpleShared).xdb', edition)[0]).find('Children')
    links = {item.attrib['href'].split('#')[0] for item in children}
    header = ['typedef struct {const char *name;float x,y,w,h;int external;} fixture_row;',
              'static const fixture_row scenario_rows[]={']
    def size(path):
        node = ET.fromstring(port_ui.source_resource(game_directory(edition), path, edition)[0])
        own = node.find('Placement/Size')
        shared = node.find('Shared')
        if own is not None and (own.findtext('Second') == 'true' or shared is None):
            return tuple(float(own.findtext('First/' + a)) for a in ('x', 'y'))
        link = shared.attrib['href'].split('#')[0]
        target = link.lstrip('/') if link.startswith('/') else posixpath.normpath(posixpath.dirname(path) + '/' + link)
        return size(target)

    for i, (resource, name, x, y, external) in enumerate(rows):
        assert resource in links
        path = resource.lstrip('/') if resource.startswith('/') else 'UI/CustomGameCreate/' + resource
        width, height = size(path)
        if y is None:
            y = 745 - height
        header.append(f'{{"{name}",{x},{y},{width},{height},{int(external)}}},')
        if external:
            menu = (0x30000 + 0x1000 * i, height)
        if resource.startswith('MapsPanel'):
            maps = 0x30000 + 0x1000 * i
    header += ['};', f'#define MENU_PANEL {menu[0]}u', f'#define MENU_HEIGHT {menu[1]}f',
               f'#define MAPS_PANEL {maps}u']
    return '\n'.join(header)


class ScenarioTitleBodyTest(unittest.TestCase):
    def test_native_text_draw_reads_live_widget_position_all_editions(self):
        """Prove from each PE that moving the title needs no CML rebuild."""
        import capstone
        import pefile
        decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                mapping = port_patches.load_contract(edition).get('addresses', {})
                refresh = int(mapping.get('00B95AC0', '00B95AC0'), 16)
                with pefile.PE(str(generated_root(edition) / 'input/H5_Game.exe')) as pe:
                    base = pe.OPTIONAL_HEADER.ImageBase
                    data = pe.get_memory_mapped_image()
                    section = next(s for s in pe.sections if s.Name.startswith(b'.rdata'))
                    raw = section.get_data()
                    primary = section.VirtualAddress + raw.index(struct.pack('<I', refresh)) - 4
                    col = struct.unpack_from('<I', data, primary - 4)[0] - base
                    td = struct.unpack_from('<I', data, col + 12)[0]
                    candidates = []
                    for at in range(0, len(raw) - 4, 4):
                        col = struct.unpack_from('<I', raw, at)[0] - base
                        if not 0 < col < len(data) - 20:
                            continue
                        signature, offset, _, descriptor = struct.unpack_from('<4I', data, col)
                        if (signature, offset, descriptor) == (0, 0x13C, td):
                            candidates.append(section.VirtualAddress + at + 4)
                    self.assertEqual(len(candidates), 1)
                    table = candidates[0]

                    def target(slot):
                        thunk = struct.unpack_from('<I', data, table + slot)[0]
                        ops = list(decoder.disasm(pe.get_data(thunk - base, 20), thunk))
                        return int(next(op.op_str for op in ops if op.mnemonic == 'jmp'), 16)

                    position_slot = {'toe': 0xD0, 'vanilla': 0xC4, 'hof': 0xCC}[edition]
                    draw, getter = target(0x38), target(position_slot)
                    draw_ops = list(decoder.disasm(pe.get_data(draw - base, 0x72), draw))
                    self.assertIn(f'dword ptr [edx + {position_slot:#x}]',
                        [op.op_str for op in draw_ops if op.mnemonic == 'call'])
                    getter_ops = list(decoder.disasm(pe.get_data(getter - base, 30), getter))
                    # IWindow thunk adjusts this to CWindow+0x10C; these fields
                    # are the widget's live +0x64/+0x68 position, read at draw.
                    for operand in ('eax, dword ptr [esi - 0xa4]', 'ecx, dword ptr [esi - 0xa8]'):
                        self.assertIn(operand, [op.op_str for op in getter_ops])
                    print(f'PASS {edition} native title draw={draw:08X} live-position getter={getter:08X}')

    def test_native_title_and_body_all_editions(self):
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                path, _ = port_patches.adapt_host_source(ROOT / 'android/host/touch_scale.c',
                    ROOT / 'build/tests' / ('scenario-title-body-' + edition), edition)
                source = path.read_text(encoding='utf8')
                actual = text_fixture.title_helpers(source) + '\n'.join(function(source, name) for name in (
                    'static int scale_named(', 'static uint32_t scale_text_child(',
                    'static int scale_text_extent(', 'static int scale_text_refresh(',
                    'static void scale_scenario_title(uint32_t root)\n',
                    'static int scale_draw_live(', 'static void scale_draw_in_canvas('))
                probe = text_fixture.PROBE.split('int main(void){', 1)[0]
                probe = probe.replace('typedef void (*void_fn)(void);', 'typedef void (*void_fn)(void);\n' + DRAW_STUBS)
                probe = probe.replace('if(a==0x5678){',
                    'machine.gp[0]^=123;machine.fp[2]=4.5;g_esp+=16;\n if(a==0x5678){')
                probe += (ROOT / 'tests/fixtures/scenario_title_body_probe.c').read_text(encoding='utf8')
                maps = port_patches.load_contract(edition).get('addresses', {})
                definitions = '\n'.join('#define ' + key + ' 0x' + maps.get(va, va) + 'u' for key, va in {
                    'REFRESH': '00B95AC0', 'VX': '00F74BE0', 'VY': '00F74BE4',
                    'PX': '00F74BF0', 'PY': '00F74BF4', 'SCENARIO': '00E3E5C4'}.items())
                compile_probe('scenario-title-body-' + edition,
                    definitions + '\n' + probe.replace('/* ACTUAL */', actual),
                    {'title_atlas.h': text_fixture.title_atlas_fixture(edition),
                     'scenario_rows.h': rows_header(edition)})

    def test_scenario_path_never_scales_or_rebuilds_title(self):
        source = (ROOT / 'android/host/touch_scale.c').read_text(encoding='utf8')
        body = function(source, 'static void scale_scenario_title(uint32_t root)\n')
        for token in ('scale_text_refresh', '0x11C', '0x120', 'void_com_host', 'scale_font_image', ' / ratio'):
            self.assertNotIn(token, body)


if __name__ == '__main__':
    unittest.main()
