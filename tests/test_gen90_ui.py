"""Owner UI regressions: factory settings, pre-draw categories and cinematic text."""
import json
from pathlib import Path
import io
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET

from PIL import Image

from test_cutscene_horplus import placement
from test_d3d_lifecycle import function
from test_static_tls import compile_probe
from test_launcher_menu import HARNESS as MENU_HARNESS

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import port_patches
import port_ui
from profile_defaults import bootstrap_profiles
from editions import game_directory


class Gen90Ui(unittest.TestCase):
    def test_factory_volumes_only_and_every_edition(self):
        registry = json.loads((ROOT / "config/editions.json").read_text())
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "config").mkdir()
            (root / "config/editions.json").write_text(json.dumps(registry))
            (root / "port.json").write_text(json.dumps({"editions": {
                e: {"game_directory": "original"} for e in ("vanilla", "hof")}}))
            for edition in ("toe", "vanilla", "hof"):
                folder = root / ("config" if edition == "toe" else "original")
                (folder / "profiles/default_profile").mkdir(parents=True, exist_ok=True)
                suffix = registry[edition]["profile_suffix"]
                auto = folder / ("profiles/autoexec" + suffix + ".cfg")
                auto.write_bytes(b"mainmenu\r\n")
                user = folder / ("profiles/default_profile/user" + suffix + ".cfg")
                original = (b"setvar sound_musicvolume = 0.4\r\nsetvar sound_sfxvolume = 0.5\r\n"
                    b"setvar Options.Tooltips.HoverTimeout = 1\r\nsetvar app_always_active = 0\r\n"
                    b"setvar gfx_dynamic_lights = 1\r\nsetvar gfx_noshadows = 0\r\n"
                    b"setvar gfx_resolution = 1024x768\r\nsetvar gfx_water_reflection = 1\r\n")
                user.write_bytes(original)
                saved = folder / ("profiles/existing/user" + suffix + ".cfg")
                saved.parent.mkdir(parents=True, exist_ok=True)
                saved.write_bytes(b"setvar sound_musicvolume = 0\r\nsetvar sound_sfxvolume = 0.2\r\n")
                before = saved.read_bytes()
                result = bootstrap_profiles(root, edition)
                patched = result["profiles/default_profile/user" + suffix + ".cfg"]
                for name in (b"sound_musicvolume", b"sound_sfxvolume"):
                    self.assertIn(b"setvar " + name + b" = 1\r\n", patched)
                    self.assertNotIn(name, result["profiles/autoexec" + suffix + ".cfg"])
                self.assertEqual(saved.read_bytes(), before)
                self.assertEqual(user.read_bytes(), original)

    def test_scale_label_index_and_exit_reaction_each_edition(self):
        for edition in ("toe", "vanilla", "hof"):
            option = next(o for o in port_ui.options(edition) if o[0] == "port_ui_scale")
            node = ET.fromstring(port_ui.option_xml(option, kind="combo"))
            self.assertEqual(node.findtext("DefaultValue1"), "6")
            self.assertEqual(node.findtext("GlobalVar1"), "port_ui_scale_item")
            self.assertEqual(option[7][6], 2.0)
            self.assertEqual([port_ui.percent(x) for x in option[7]],
                             ["50%", "75%", "100%", "125%", "150%", "175%", "200%"])
            members = port_ui.gamepad_button(game_directory(edition), edition)
            button = ET.fromstring(members["UI/MainMenu2/Quit.(WindowMSButton).xdb"])
            command = button.find("ButtonStates/Item/CommandsOnEnterState/Commands/Item")
            self.assertIn("/UI/PortSwitchGame.", command.get("href"))
            scenes = port_ui.cutscene_horplus(game_directory(edition), edition)
            text = ET.fromstring(scenes["UI/DialogueScreen/HeroText.(WindowTextView).xdb"])
            self.assertEqual(text.findtext("Placement/Size/First/y"), "126")

    def test_categories_precede_layout_and_render(self):
        source = (ROOT / "android/host/touch_queue.c").read_text()
        for signature in ("void void_touch_pump(void)", "void void_touch_render_frame_pump(void)"):
            body = function(source, signature)
            self.assertLess(body.index("void_touch_menu_pump();"), body.index("void_touch_scale_pump();"))
        source = (ROOT / "android/host/touch_engine.c").read_text()
        body = source[source.index("void void_android_return_to_launcher(void);"):source.index("\n#endif", source.index("void void_android_return_to_launcher(void);"))]
        harness = MENU_HARNESS.replace("    assert(n==0&&!args);", "    if(va==0x75C030) {assert(self==mock_screen&&n==1&&args[0]==UINT32_MAX);categories++;return 0;}\n    assert(n==0&&!args);")
        harness = harness.replace("static int originals,", "static int categories;\nstatic int originals,")
        harness = harness.replace("int main(void) {", "int main(void) {\nMEM32(mock_screen)=0xE3DA1C;MEM32(mock_screen+0xA0)=0x200;MEM32(mock_screen+0x1BC)=2;\nport_menu_pump();assert(categories==1);port_menu_pump();assert(categories==1);\nMEM32(mock_screen+0xA0)=MEM32(mock_screen+0x1BC)=0;")
        compile_probe("gen90-battle-options", harness, {"launcher_menu.h": body})

    def test_cinematic_font_scope_each_edition(self):
        for edition in ("toe", "vanilla", "hof"):
            path, _ = port_patches.adapt_host_source(ROOT / "android/host/touch_scale.c",
                ROOT / "build/tests/gen90-text" / edition, edition)
            source = path.read_text()
            signatures = ("static void scale_observe_canvas(", "static float scale_size(",
                "static float scale_native_position(", "static int scale_named(", "static int scale_rect(",
                "static int scale_has_text(", "static uint32_t scale_text_child(", "static int scale_text_refresh(",
                "static int scale_text_extent(", "static int scale_build_text(", "static int cinematic_static_build(",
                "static void cinematic_fit_text(", "static void cinematic_log_layout(",
                "static void scale_cinematic_text(uint32_t window, unsigned depth, unsigned *remaining)\n{")
            actual = "\n".join(function(source, signature) for signature in signatures)
            addresses = {} if edition == "toe" else port_patches.load_contract(edition)["addresses"]
            constants = {"VIRTUAL_X": "00F74BE0", "VIRTUAL_Y": "00F74BE4",
                "PHYSICAL_X": "00F74BF0", "PHYSICAL_Y": "00F74BF4",
                "CML_REFRESH": "00B95AC0", "STATIC_REFRESH": "00ABE980", "WRAP": "00000007",
                "MEASURE": "00000008", "VIDEO": "00E3D1EC"}
            defines = "\n".join("#define " + key + " 0x" + addresses.get(value, value) + "u"
                                for key, value in constants.items())
            game = game_directory(edition)
            members = port_ui.cutscene_horplus(game, edition)
            rows, labels, resize = [], [], []
            for folder, name, kind in (("DialogueScreen", "HeroText", "WindowTextView"),
                    ("DialogueScreen", "HeroName", "WindowTextView"), ("DialogueScreen", "DialoguePanel", "WindowSimple"),
                    ("DialogueScreen", "SkipScene", "WindowMSButton"), ("CutsceneScreen", "SubtitlesArea", "WindowStaticText")):
                resource = f"UI/{folder}/{name}.({kind}).xdb"
                rows.append("{" + ",".join(map(str, placement(game, edition, members, resource))) + "}")
                node = ET.fromstring(members[resource])
                labels.append(json.dumps(node.findtext("Name")))
                resize.append(str(int(node.findtext("ResizeOnTextSet") == "true")))
            dds = port_ui.source_resource(game, "UI/DialogueScreen/DialoguePanel.(Texture).dds", edition)[0]
            alpha = Image.open(io.BytesIO(dds)).getchannel("A")
            last_translucent = alpha.point(lambda a: 255 if a < 255 else 0).getbbox()[3]
            layout = (f"#define OPAQUE_START {last_translucent}\n#define TEXTURE_ROWS {alpha.height}\n"
                      + "static const float rows[][10]={" + ",".join(rows) + "};\n"
                      + "static const char *labels[]={" + ",".join(labels) + "};\n"
                      + "static const int auto_height[]={" + ",".join(resize) + "};\n")
            harness = (ROOT / "tests/fixtures/cinematic_text_probe.c").read_text()
            compile_probe("gen90-text-" + edition, defines + "\n" + harness,
                          {"layout.h": layout, "cinematic_impl.h": actual})


if __name__ == "__main__":
    unittest.main()
