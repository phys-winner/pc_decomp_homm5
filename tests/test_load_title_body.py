"""Save/Load native titles, body hit rectangles and retained-layer draw ordering."""
from functools import lru_cache
import math
import posixpath
import re
import unittest
import xml.etree.ElementTree as ET

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe
import test_scale_text_fit  # Installs the project's tools import path.
import port_patches
import port_ui
from editions import game_directory


@lru_cache(None)
def resource_layouts(edition):
    """Resolve effective XML placement, including the shipped legacy migration.

    Read XML only: no textures, font images, COM objects or device state.
    Header height is subsequently replaced by the observed auto-height (36/34).
    """
    game = game_directory(edition)
    overlay = port_ui.legacy_widescreen(game, game_directory('toe'), edition, {})
    overlay = {key.lower(): value for key, value in overlay.items()}

    @lru_cache(None)
    def node(path):
        data = overlay.get(path.lower())
        if data is None:
            data = port_ui.source_resource(game, path, edition)[0]
        return ET.fromstring(data)

    def linked(path, href):
        target = href.split('#')[0]
        return target.lstrip('/') if target.startswith('/') else posixpath.normpath(posixpath.dirname(path) + '/' + target)

    def field(path, key):
        own, shared = node(path).find('Placement/' + key), node(path).find('Shared')
        if own is not None and (own.findtext('Second') == 'true' or shared is None):
            return own.find('First')
        return field(linked(path, shared.attrib['href']), key)

    modes = {'EPA_LOW_END': 0, 'ERA_CENTER': 1, 'EPA_HIGH_END': 2, 'EPA_MARGIN': 3}
    result = []
    for screen in ('Load', 'Save', 'LoadCampaign', 'LoadDialogScene', 'LoadCombatReplay'):
        path = 'UI/' + screen + '.(WindowScreenShared).xdb'
        try:
            children = node(path).findall('Children/Item')
        except (FileNotFoundError, KeyError):
            continue
        rows = []
        for item in children:
            child = linked(path, item.attrib['href'])
            vectors = [[float(field(child, key).findtext(axis)) for axis in ('x', 'y')]
                       for key in ('Position', 'Size', 'LowerMargin', 'UpperMargin')]
            rows.append(dict(path=child, name=node(child).findtext('Name') or '',
                             visible=node(child).findtext('Visible') != 'false',
                             title=child.endswith('Header.(WindowTextView).xdb'),
                             modes=[modes[field(child, key).text] for key in ('HorAllign', 'VerAllign')],
                             vectors=vectors))
        result.append((screen, rows))
    return result


def rows_header(edition):
    def number(value):
        return f'{float(value):.9f}f'

    layouts = [(screen, rows) for screen, rows in resource_layouts(edition)
               if next(row for row in rows if row['title'])['modes'] == [1, 1]]
    result = ['typedef struct {const char *name; int visible,title; unsigned mode[2]; float v[4][2];} fixture_row;']
    for screen, rows in layouts:
        result.append('static const fixture_row rows_' + screen + '[]={')
        for row in rows:
            vectors = ','.join('{' + ','.join(map(number, vector)) + '}' for vector in row['vectors'])
            result.append('{"%s",%d,%d,{%d,%d},{%s}},' %
                          (row['name'], row['visible'], row['title'], *row['modes'], vectors))
        result.append('};')
    result += ['typedef struct {const char *name; const fixture_row *rows; unsigned count;} fixture_case;',
               'static const fixture_case cases[]={']
    for screen, _ in layouts:
        result.append('{"%s",rows_%s,sizeof rows_%s/sizeof *rows_%s},' % ((screen,) * 4))
    result += ['};', '#define HOF ' + str(int(edition == 'hof'))]
    return '\n'.join(result)


class LoadTitleBodyTest(unittest.TestCase):
    def test_resource_family_and_native_header_margin(self):
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                layouts = dict(resource_layouts(edition))
                self.assertIn('Save', layouts)
                self.assertIn('Load', layouts)
                for rows in layouts.values():
                    self.assertTrue(any(row['name'] == 'saveslist' for row in rows))
                    self.assertTrue(any(row['vectors'][1] == [624, 574] for row in rows))
                    header = next(row for row in rows if row['title'])
                    self.assertEqual(header['vectors'][1][0], 625)
                    # Vanilla's dormant combat-replay resource retained absolute
                    # placement; it does not use this centred header clamp.
                    self.assertIn(header['modes'], ([1, 1], [0, 0]))
                header = next(row for row in layouts['Load'] if row['title'])
                native_y = math.trunc((768 - 36) / 2) + header['vectors'][0][1]
                self.assertEqual(native_y, 59 if edition == 'hof' else 49)
                paper = next(row for row in layouts['Load'] if row['path'].endswith('/Background.(WindowSimple).xdb'))
                self.assertEqual(paper['vectors'][1], [1024, 768])

    def test_actual_geometry_and_draw_all_editions(self):
        for edition in ('toe', 'vanilla', 'hof'):
            with self.subTest(edition=edition):
                path, _ = port_patches.adapt_host_source(ROOT / 'android/host/touch_scale.c',
                    ROOT / 'build/tests' / ('load-title-body-' + edition), edition)
                source = path.read_text(encoding='utf8')
                signatures = ('static float scale_native_position(', 'static float scale_clamp(',
                    'static int scale_centred_on_full(', 'static float scale_anchor_shift(',
                    'static int scale_rect(', 'static int scale_named(', 'static float scale_size(',
                    'static void scale_place(', 'static uint32_t scale_text_child(',
                    'static int scale_text_extent(', 'static void scale_load_title(uint32_t root, float width, float height)\n',
                    'static void scale_load_layer_title(', 'static int scale_prepare_layer(const scale_layer *layer)\n',
                    'static int scale_draw_live(', 'static void scale_draw_in_canvas(', 'static void scale_layer_draw(',
                    'static float scale_load_column_extra(')
                anchor = function(source, 'static void scale_anchor(')
                self.assertIn('scale_load_column_extra(child, placement, parent)', anchor)
                self.assertIn('shift[1] += column_extra;', anchor)
                self.assertIn('scale_near(y, position[1] + shift[1])) continue;', anchor)
                code = '\n'.join(function(source, name) for name in signatures)
                types = re.search(r'typedef struct \{\n    uint32_t screen, root, window, type, resource;.*?\} scale_layer;', source, re.S)[0]
                types += '\n' + re.search(r'typedef struct \{\n    float view_w, view_h;.*?\} scale_pass;', source, re.S)[0]
                maps = port_patches.load_contract(edition).get('addresses', {})
                constants = {'VX': '00F74BE0', 'VY': '00F74BE4', 'PX': '00F74BF0', 'PY': '00F74BF4', 'REFRESH': '00B95AC0'}
                definitions = '\n'.join('#define ' + key + ' 0x' + maps.get(value, value) + 'u' for key, value in constants.items())
                fixture = (ROOT / 'tests/fixtures/load_title_body_probe.c').read_text(encoding='utf8')
                fixture = fixture.replace('/* TYPES */', types).replace('/* ACTUAL */', code)
                compile_probe('load-title-body-' + edition, definitions + '\n' + fixture, {'load_rows.h': rows_header(edition)})
                if edition == 'toe':
                    negative = fixture.replace(function(fixture, signatures[10]),
                        'static void scale_load_title(uint32_t root,float width,float height){(void)root;(void)width;(void)height;}')
                    with self.assertRaisesRegex(AssertionError, 'Assertion failed'):
                        compile_probe('load-title-body-reject-no-move', definitions + '\n' + negative, {'load_rows.h': rows_header(edition)})
                    negative = fixture.replace('fixture_layout(self,(const float*)GPTR(*args));',
                        'MEMF(self+0x68)=native_axis(scale_placement(self),1,(const float*)GPTR(*args));')
                    with self.assertRaisesRegex(AssertionError, 'Assertion failed'):
                        compile_probe('load-title-body-reject-draw-only', definitions + '\n' + negative, {'load_rows.h': rows_header(edition)})


if __name__ == '__main__':
    unittest.main()
