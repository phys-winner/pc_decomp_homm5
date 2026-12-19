"""Save-list touch hover has visible artwork without changing native tap routing."""
from pathlib import Path
import sys
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import port_ui
from editions import game_directory


class SaveLoadHighlightsTest(unittest.TestCase):
    def assert_only_hover_changed(self, original, changed, highlight):
        before, after = ET.fromstring(original), ET.fromstring(changed)
        for old, new in zip(before.findall("VisualStates/Item"), after.findall("VisualStates/Item")):
            foreground = new.find("MouseOver/Foreground")
            self.assertEqual(foreground.get("href"), highlight)
            foreground.attrib = dict(old.find("MouseOver/Foreground").attrib)
        self.assertEqual(ET.tostring(before), ET.tostring(after))

    def test_native_resources_in_all_editions(self):
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition):
                game = game_directory(edition, ROOT)
                settings = "UI/Common/DlgButtons/Button_122_34.(WindowMSButtonShared).xdb"
                skin = ET.fromstring(port_ui.source_resource(game, settings, edition)[0])
                highlight = "/UI/Common/DlgButtons/" + skin.find("VisualStates/Item/MouseOver/Foreground").get("href")
                port_ui.source_resource(game, highlight.split("#")[0].lstrip("/"), edition)
                members = port_ui.save_load_highlights(game, edition)
                self.assertEqual(set(members), {
                    f"UI/SaveLoad/{name}.(WindowMSButtonShared).xdb"
                    for name in ("Delete", "LoadSpecific/Load", "SaveSpecific/Save")})
                for name, changed in members.items():
                    original = port_ui.source_resource(game, name, edition)[0]
                    self.assert_only_hover_changed(original, changed, highlight)

    def test_distinct_hover_is_preserved_and_every_state_is_patched(self):
        data = b'''<WindowMSButtonShared><VisualStates>
          <Item><Normal><Background href="idle"/></Normal>
            <MouseOver><Background href="idle"/><Foreground/></MouseOver>
            <Pushed><Background href="pressed"/></Pushed></Item>
          <Item><Normal><Background href="idle2"/></Normal>
            <MouseOver><Background href="custom-hover"/><Foreground/></MouseOver>
            <Pushed><Background href="pressed2"/></Pushed></Item>
          </VisualStates><TriggerMode>BCST_ON_RELEASE</TriggerMode></WindowMSButtonShared>'''
        for edition in ("toe", "vanilla", "hof"):
            with patch.object(port_ui, "source_resource", return_value=(data, "fixture")) as source:
                members = port_ui.save_load_highlights("unused", edition)
                self.assertEqual(source.call_count, 3)
                self.assertTrue(all(call.args[2] == edition for call in source.call_args_list))
                for changed in members.values():
                    node = ET.fromstring(changed)
                    self.assertEqual([s.find("MouseOver/Background").get("href")
                                      for s in node.findall("VisualStates/Item")],
                                     ["idle", "custom-hover"])
                    states = node.findall("VisualStates/Item")
                    self.assertTrue(states[0].find("MouseOver/Foreground").get("href").startswith("/UI/Common/DlgButtons/"))
                    self.assertIsNone(states[1].find("MouseOver/Foreground").get("href"))
                    self.assertEqual(node.findtext("TriggerMode"), "BCST_ON_RELEASE")

    def test_malformed_resource_fails_before_packaging(self):
        data = b'<WindowMSButtonShared><VisualStates><Item/></VisualStates></WindowMSButtonShared>'
        with patch.object(port_ui, "source_resource", return_value=(data, "fixture")):
            with self.assertRaisesRegex(ValueError, "missing save/load button background"):
                port_ui.save_load_highlights("unused")


if __name__ == "__main__":
    unittest.main()
