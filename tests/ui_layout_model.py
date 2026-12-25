"""The window resources of the three editions and the original layout rules, for tests.

Reads the same .pak archives as the port (optionally with the port's own overlay on top), resolves
Shared chains the way the engine does and lays a screen out with the rules of 0x00A50560 / 0x00A4D630
(children) and 0x00488330 (a ToE root: HorAlign / VerAlign; an older root: its own Placement)."""
import math
import posixpath
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

import port_ui

MODES = {"EPA_LOW_END": 0, "ERA_CENTER": 1, "EPA_HIGH_END": 2, "EPA_MARGIN": 3}
ALIGNS = {"ALIGN_LOW_END": 0, "ALIGN_CENTER": 1, "ALIGN_HIGH_END": 2, "ALIGN_SCREEN": 3}


def base_canvas(aspect):
    """0x00B295D0: the 100% canvas of a display."""
    if aspect > 1.3333334:
        return float(math.floor(768 * aspect + .99)), 768.0
    return 1024.0, float(math.floor(1024 / aspect + .99))


class Layouts:
    def __init__(self, game_dir, edition, members=None):
        self.edition, self.index, self.nodes = edition, {}, {}
        for pak in reversed(port_ui.resource_archives(edition)):
            path = Path(game_dir) / pak
            if path.is_file():
                with zipfile.ZipFile(path) as archive:
                    for name in archive.namelist():
                        if name.lower().startswith("ui/") and name.lower().endswith(".xdb"):
                            self.index[name.lower()] = (name, archive.read(name))
        for name, data in (members or {}).items():
            if name.lower().endswith(".xdb"):
                self.index[name.lower()] = (name, data)

    def __contains__(self, name):
        return name.lower() in self.index

    def node(self, name):
        key = name.lower()
        if key not in self.nodes:
            self.nodes[key] = ET.fromstring(self.index[key][1])
        return self.nodes[key]

    @staticmethod
    def linked(name, href):
        path = href.split("#", 1)[0]
        return path.lstrip("/") if path.startswith("/") else posixpath.normpath(posixpath.dirname(name) + "/" + path)

    def shared(self, name):
        node = self.node(name).find("Shared")
        target = self.linked(name, node.get("href")) if node is not None and node.get("href") else None
        return target if target and target in self else None

    def field(self, name, label):
        own, shared = self.node(name).find("Placement/" + label), self.shared(name)
        if own is not None and (own.findtext("Second") == "true" or not shared):
            return own.find("First")
        return self.field(shared, label) if shared else None

    def vector(self, name, label):
        node = self.field(name, label)
        return (0.0, 0.0) if node is None else tuple(float(node.findtext(axis)) for axis in "xy")

    def modes(self, name):
        return tuple(MODES[self.field(name, label).text] for label in ("HorAllign", "VerAllign"))

    def children(self, name):
        shared = self.shared(name)
        own = [self.linked(name, item.get("href")) for item in self.node(name).findall("Children/Item") if item.get("href")]
        return [child for child in (self.children(shared) if shared else []) + own
                if child in self and self.node(child).find("Placement") is not None]

    def background(self, name):
        while name:
            node = self.node(name).find("Background")
            if node is not None and node.get("href"):
                return self.linked(name, node.get("href"))
            name = self.shared(name)
        return None

    def title(self, name):
        return self.node(name).findtext("Name") or ""

    def visible(self, name):
        return self.node(name).findtext("Visible") != "false"

    def aligns(self, name):
        """The ToE root policy (HorAlign, VerAlign); None for the older schema."""
        node = self.node(name)
        found = [node.findtext(label) for label in ("HorAlign", "VerAlign")]
        return tuple(ALIGNS[item] for item in found) if all(item in ALIGNS for item in found) else None

    def place(self, name, parent):
        position, size, low, high = (self.vector(name, label) for label in ("Position", "Size", "LowerMargin", "UpperMargin"))
        lows, highs = [], []
        for axis, mode in enumerate(self.modes(name)):
            span = parent[axis + 2] - parent[axis]
            extent = span - low[axis] - high[axis] if mode == 3 else size[axis]
            offset = (low[axis] if mode == 3 else position[axis] + span - extent if mode == 2 else
                      position[axis] + math.trunc((span - math.trunc(extent)) * .5) if mode == 1 else position[axis])
            lows.append(parent[axis] + offset)
            highs.append(parent[axis] + offset + extent)
        return (*lows, *highs)

    def screens(self):
        return [name for key, (name, _) in sorted(self.index.items()) if key.endswith(".(windowscreen).xdb")]

    def rows(self, screen, depth=3):
        """The tree in depth-first order: (parent row, resource, name, visible, modes, position, size, low, high)."""
        out = []

        def walk(name, parent, level):
            row = len(out)
            out.append((parent, name, self.title(name), self.visible(name), self.modes(name),
                        *(self.vector(name, label) for label in ("Position", "Size", "LowerMargin", "UpperMargin"))))
            if level < depth:
                for child in self.children(name):
                    walk(child, row, level + 1)

        walk(screen, -1, 0)
        return out
