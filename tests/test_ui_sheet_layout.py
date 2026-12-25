"""Windows drawn on a parchment stay where the game's own layout puts them on it.

Runs the whole touch_scale.c on the window trees of all three editions (the game's archives plus the
port's overlay) for wide, 2:1, 16:9 and 4:3 displays at interface scales 100..200%."""
import functools
import math
import subprocess
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import port_ui
from editions import game_directory
from test_static_tls import ROOT, compile_probe
from test_touch_scale import portable_scale
from ui_layout_model import Layouts, base_canvas

DISPLAYS = ((2424, 1080), (2160, 1080), (1920, 1080), (1680, 1264), (1024, 768))
PERCENTS = (100, 110, 125, 150, 200)


@functools.cache
def layouts(edition):
    game = Path(ROOT) / game_directory(edition, ROOT)
    toe = Path(ROOT) / game_directory("toe", ROOT)
    return Layouts(game, edition, port_ui.legacy_widescreen(game, toe, edition, {}))


def implementation(path=None):
    source = Path(path or ROOT / "android/host/touch_scale.c").read_text(encoding="utf-8")
    for name in ("host.h", "audio_native.h", "input.h", "touch.h"):
        source = source.replace(f'#include "{name}"\n', "")
    return portable_scale("\n".join(line for line in source.splitlines()
                                    if not line.startswith("extern int void_android_")))


def number(value):
    return format(value, ".9g") + ("" if "." in format(value, ".9g") or "e" in format(value, ".9g") else ".") + "f"


def pair(values):
    return "{" + ", ".join(number(value) for value in values) + "}"


def tree_header(edition, target):
    data, lines, screens = layouts(edition), [], []
    for index, screen in enumerate(data.screens()):
        rows = data.rows(screen, 2)
        lines.append(f"static const row rows_{index}[] = {{")
        for parent, _, name, visible, modes, position, size, low, high in rows:
            lines.append(f'    {{{parent}, "{name}", {int(visible)}, {{{modes[0]}, {modes[1]}}}, {pair(position)}, '
                         f"{pair(size)}, {pair(low)}, {pair(high)}}},")
        lines.append("};")
        align = data.aligns(screen) or (-1, -1)
        screens.append(f'    {{"{screen[3:-len(".(WindowScreen).xdb")]}", {{{align[0]}, {align[1]}}}, {len(rows)}, rows_{index}}},')
    path = Path(target).as_posix()
    return "\n".join(lines + ["static const tree trees[] = {"] + screens + ["};", f'#define OUT_PATH "{path}"', ""])


@functools.cache
def measured(edition, path=None, variant=None):
    """{(screen, width, height, percent): (fitted percent, canvas, {row: rectangle})}"""
    name = "ui-sheet-" + edition + ("" if path is None else "-reference") + ("" if variant is None else "-variant")
    folder = ROOT / "build/tests" / name
    folder.mkdir(parents=True, exist_ok=True)
    target = folder / "rects.txt"
    probe = (ROOT / "tests/fixtures/ui_sheet_layout_probe.c").read_text(encoding="utf-8")
    compile_probe(name, ("" if edition == "toe" else "#define HOMM5_LEGACY_UI 1\n") + probe,
                  {"touch_scale_impl.h": implementation(path) if variant is None else variant, "ui_trees.h": tree_header(edition, target)},
                  extra_flags=("/wd4505", "/wd4456", "/wd4221", "/wd4204"))
    result, rects = {}, None
    for line in target.read_text().splitlines():
        fields = line.split()
        if fields[0] == "@":
            rects = {}
            result[(fields[1], int(fields[2]), int(fields[3]), int(fields[4]))] = (
                int(fields[5]), (float(fields[6]), float(fields[7])), rects)
        else:
            x, y, width, height = (float(value) for value in fields[1:])
            rects[int(fields[0])] = (x, y, x + width, y + height)
    return result


def holds(outer, inner):
    return (inner[0] >= outer[0] - 1 and inner[1] >= outer[1] - 1 and
            inner[2] <= outer[2] + 1 and inner[3] <= outer[3] + 1)


def sheets(edition, screen):
    """{row: row of its sheet} by the game's own 1024x768 rectangles, and those rectangles."""
    data = layouts(edition)
    rows = data.rows(screen, 2)
    rects, found = [], {}
    for parent, name, *_ in rows:
        rects.append(data.place(name, rects[parent]) if parent >= 0 else (0.0, 0.0, 1024.0, 768.0))

    def shown(row):
        return row < 0 or (rows[row][3] and shown(rows[row][0]))

    centred = [row for row in range(1, len(rows)) if rows[row][4] == (1, 1) and shown(row) and
               (rows[row][0] == 0 or (rows[rows[row][0]][0] == 0 and rects[rows[row][0]] == rects[0]))]
    for row in centred:
        outer = [other for other in centred if other != row and rows[other][0] == rows[row][0] and
                 holds(rects[other], rects[row]) and rects[other] != rects[row]]
        if outer:
            found[row] = max(outer, key=lambda other: (rects[other][2] - rects[other][0]) * (rects[other][3] - rects[other][1]))
    return found, rects, rows


class UiSheetLayoutTest(unittest.TestCase):
    def test_corner_scroll_covers_no_control(self):
        """A menu scroll in the corner may not cover more than its blank margin of a control that is free at 100%."""
        def depth(a, b):
            return min(min(a[2], b[2]) - max(a[0], b[0]), min(a[3], b[3]) - max(a[1], b[1]))

        fitted = {}
        for edition in ("toe", "vanilla", "hof"):
            data, result, checks, covered = layouts(edition), measured(edition), 0, []
            rows = {screen[3:-len(".(WindowScreen).xdb")]: data.rows(screen, 2) for screen in data.screens()}
            for (screen, width, height, percent), (fit, _, rects) in result.items():
                if screen == "MPCreate":
                    fitted[edition, width / height > 2.2, percent] = fit
                if percent == 100:
                    continue
                base, tree = result[screen, width, height, 100][2], rows[screen]
                corners = [row for row in rects if tree[row][0] == 0 and 1 not in tree[row][4] and 3 not in tree[row][4] and
                           tree[row][6][0] >= 64 and tree[row][6][1] >= 32 and max(map(abs, tree[row][5])) <= 64]
                controls = [row for row in rects if tree[row][0] > 0 and tree[tree[row][0]][0] == 0 and tree[tree[row][0]][4] == (1, 1)]
                for corner in corners:
                    for control in controls:
                        if control in base and corner in base and depth(base[corner], base[control]) <= 0:
                            checks += 1
                            if depth(rects[corner], rects[control]) > 9:
                                covered.append((screen, width, height, percent, fit, tree[control][1]))
            self.assertGreater(checks, 1000, edition)
            self.assertEqual(covered, [], edition)
            self.assertEqual(fitted[edition, True, 200], 111)       # room beside the parchment: nothing to give up

    def test_content_stays_on_its_sheet(self):
        """Every scale, display and edition: the offsets inside a parchment are the original ones."""
        for edition in ("toe", "vanilla", "hof"):
            data, seen, checks = layouts(edition), set(), 0
            result = measured(edition)
            for screen in data.screens():
                short = screen[3:-len(".(WindowScreen).xdb")]
                found, original, rows = sheets(edition, screen)
                if "PWLScreen" in short:
                    continue  # The loading screen has its own layout (test_loading_layout).
                for row, sheet in found.items():
                    wanted = [original[row][axis] - original[sheet][axis] for axis in (0, 1)]
                    for display in DISPLAYS:
                        for percent in PERCENTS:
                            fitted, canvas, rects = result[(short, *display, percent)]
                            got = [rects[row][axis] - rects[sheet][axis] for axis in (0, 1)]
                            for axis in (0, 1):
                                self.assertLessEqual(abs(got[axis] - wanted[axis]), 1,
                                                     f"{edition} {rows[row][1]} on {rows[sheet][1]} {display} {percent}% "
                                                     f"(shown at {fitted}%): offset {got}, original {wanted}")
                            self.assertTrue(rects[row][0] >= -.01 and rects[row][1] >= -.01 and
                                            rects[row][2] <= canvas[0] + 1 and rects[row][3] <= canvas[1] + 1,
                                            f"{edition} {rows[row][1]} {display} {percent}%: {rects[row]} outside {canvas}")
                            checks += 1
                    seen.add(short)
            self.assertLessEqual({"CustomGameCreate", "CustomGameWait", "MPCreate", "MPWait", "HotSeat", "HotSeatWait",
                                  "Load", "Save", "MPProfile"} | (set() if edition == "hof" else {"LoadCampaign"}), seen, edition)
            print(edition, "screens with a sheet:", len(seen), "checked positions:", checks)

    def test_owner_windows_keep_the_recorded_offsets(self):
        """The windows of the 2026-12-23 complaints: positions on the parchment, read from the original resources."""
        recorded = {
            "CustomGameCreate": ("Background", {"SelectScenario": (39, 45), "LeftBg": (38, 89), "RightBg": (672, 89), "MapsPanel": (47, 103)}),
            "CustomGameWait": ("Background", {"ScreenHeader": (39, 45), "PlayersPanel": (38, 89), "MapDescription": (633, 89)}),
            "MPCreate": ("Back", {"Header": (62, 50), "MapsPanel": (71, 95), "MapInfo": (72, 413), "Options": (707, 95)}),
        }
        for edition in ("toe", "vanilla", "hof"):
            data, result = layouts(edition), measured(edition)
            for short, (sheet, offsets) in recorded.items():
                tree = data.rows("UI/" + short + ".(WindowScreen).xdb", 2)
                level = next((index for index, row in enumerate(tree) if row[2] == "Main"), 0)
                rows = {Path(row[1]).name.split(".(")[0]: index for index, row in enumerate(tree) if row[0] == level}
                for (screen, *shape), (_, _, rects) in result.items():
                    if screen != short:
                        continue
                    for name, wanted in offsets.items():
                        got = [rects[rows[name]][axis] - rects[rows[sheet]][axis] for axis in (0, 1)]
                        for axis in (0, 1):
                            self.assertLessEqual(abs(got[axis] - wanted[axis]), 1, (edition, short, name, shape, got, wanted))

    def test_windows_anchored_one_by_one_are_rejected(self):
        source = implementation()
        call = "if (window) scale_sheet_shift("
        self.assertEqual(source.count(call), 1)
        result = measured("toe", None, source.replace(call, "if (0) scale_sheet_shift("))
        found, original, _ = sheets("toe", "UI/CustomGameWait.(WindowScreen).xdb")
        rects = result[("CustomGameWait", 2424, 1080, 200)][2]
        # The owner's picture: the parchment stopped at the edge, its panels 21 units above their place.
        self.assertEqual({round(rects[row][1] - rects[sheet][1] - original[row][1] + original[sheet][1])
                          for row, sheet in found.items()}, {-21})


if __name__ == "__main__":
    unittest.main()
