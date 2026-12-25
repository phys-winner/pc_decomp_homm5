"""The Vanilla and Hammers of Fate twins of what android/host/cull_native.c names, proved from the three images.

From the traversal (0x00A904D0) and three slots of the vertex combiner the bodies are walked in parallel: every
instruction must agree in mnemonic and operands. A constant may differ only where both are image addresses, and then
one address must have one twin everywhere; other differing displacements are structure layout and are listed. A body
that differs in length ends its branch of the walk: the native code calls such functions, it does not repeat them.

    python -X utf8 tools/cull_address_map.py            # the map, the layout differences, the bodies that differ
    python -X utf8 tools/cull_address_map.py --json     # {"vanilla": {"addresses": .., "layout": .., "differs": ..}, ..}

tests/test_cull_native.py runs it against the contracts (config/<edition>.patches.json) and the native source."""
import json
from pathlib import Path
import re
import struct
import sys

import capstone
import pefile

from editions import generated_root

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "android/host/cull_native.c"
ENTRY = {"toe": 0x00A904D0, "vanilla": 0x00ADF330, "hof": 0x00BF9B20}
COMBINER = b".?AVCVBCombiner@NGScene@@"
SLOTS = (0x24, 0x28, 0x30)               # its slots: the sphere, the sub-spheres, "out of sight"
HEX = re.compile(r"0x[0-9a-f]+")
LOW, HIGH = 0x00401000, 0x01400000        # the image


class Image:
    def __init__(self, edition):
        self.pe = pefile.PE(str(generated_root(edition) / "input/H5_Game.exe"), fast_load=True)
        self.base = self.pe.OPTIONAL_HEADER.ImageBase
        self.bytes = self.pe.get_memory_mapped_image()
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)

    def u32(self, va):
        return struct.unpack_from("<I", self.bytes, va - self.base)[0]

    def body(self, va):
        """The instructions reachable from va without calls, by address."""
        seen, todo = {}, [va]
        while todo:
            at = todo.pop()
            while at not in seen:
                offset = at - self.base
                i = seen[at] = next(self.md.disasm(self.bytes[offset:offset + 16], at))
                if i.mnemonic == "jmp":
                    if not i.op_str.startswith("0x"):
                        break
                    at = int(i.op_str, 16)
                    continue
                if i.mnemonic[0] == "j" and i.op_str.startswith("0x"):
                    todo.append(int(i.op_str, 16))
                if i.mnemonic.startswith("ret") or i.mnemonic == "int3":
                    break
                at += i.size
        return [seen[k] for k in sorted(seen)]

    def vtable(self, name):
        """The primary vtable of a class, by its RTTI name."""
        at = self.bytes.index(name + b"\0")
        pattern = struct.pack("<I", self.base + at - 8)
        found, i = [], self.bytes.find(pattern)
        while i >= 0:
            locator = i - 12
            if self.bytes[locator:locator + 8] == bytes(8):
                j = self.bytes.find(struct.pack("<I", self.base + locator))
                while j >= 0:
                    found.append(self.base + j + 4)
                    j = self.bytes.find(struct.pack("<I", self.base + locator), j + 1)
            i = self.bytes.find(pattern, i + 1)
        if len(found) != 1:
            raise SystemExit("%d vtables of %r" % (len(found), name))
        return found[0]


def compare(first, second):
    """(code pairs, data pairs, layout differences) of two bodies, or the reason why they are not the same code."""
    if len(first) != len(second):
        return "length %d / %d" % (len(first), len(second))
    place = {i.address: k for k, i in enumerate(first)}
    code, data, layout = {}, {}, []
    for a, b in zip(first, second):
        x, y = HEX.findall(a.op_str), HEX.findall(b.op_str)
        if a.mnemonic != b.mnemonic or HEX.sub("#", a.op_str) != HEX.sub("#", b.op_str):
            return "%X: %s %s / %s %s" % (a.address, a.mnemonic, a.op_str, b.mnemonic, b.op_str)
        for u, v in zip((int(t, 16) for t in x), (int(t, 16) for t in y)):
            if a.mnemonic[0] in "cj" and a.mnemonic[:2] != "cm" and a.op_str.startswith("0x"):
                if u not in place or v != second[place[u]].address:
                    code[u] = v
            elif LOW <= u < HIGH and LOW <= v < HIGH:
                data[u] = v
            elif u != v:
                if max(u, v) >= 0x1000 or "[" not in a.op_str:
                    return "%X: %s %s / %s" % (a.address, a.mnemonic, a.op_str, b.op_str)
                layout.append((a.address, u, v))
    return code, data, layout


def twins(edition, depth=7):
    toe, other = Image("toe"), Image(edition)
    first, second = toe.vtable(COMBINER), other.vtable(COMBINER)
    todo = [(ENTRY["toe"], ENTRY[edition], 0)] + [(toe.u32(first + s), other.u32(second + s), 0) for s in SLOTS]
    code, data, layout, differs = {}, {}, {}, {}
    while todo:
        a, b, level = todo.pop(0)
        if a in code:
            if code[a] != b:
                raise SystemExit("%s: %08X has two twins, %08X and %08X" % (edition, a, code[a], b))
            continue
        code[a] = b
        if level > depth:
            continue
        result = compare(toe.body(a), other.body(b))
        if isinstance(result, str):
            differs[a] = result
            continue
        for x, y in result[1].items():
            if data.setdefault(x, y) != y:
                raise SystemExit("%s: %08X has two twins, %08X and %08X" % (edition, x, data[x], y))
        if result[2]:
            layout[a] = result[2]
        todo += [(x, y, level + 1) for x, y in sorted(result[0].items())]
    return {"addresses": {"%08X" % k: "%08X" % v for k, v in sorted({**code, **data}.items())},
            "layout": {"%08X" % k: ["%08X: %X -> %X" % row for row in v] for k, v in sorted(layout.items())},
            "differs": {"%08X" % k: v for k, v in sorted(differs.items())}}


def source_addresses(text=None):
    """The guest addresses in the native source: what the contracts must list for it."""
    text = SOURCE.read_text(encoding="utf-8") if text is None else text
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return sorted({a.upper() for a in re.findall(r"(?:0x|sub_)([0-9A-Fa-f]{8})(?![0-9A-Fa-f])", text)
                   if LOW <= int(a, 16) < HIGH})


if __name__ == "__main__":
    result = {edition: twins(edition) for edition in ("vanilla", "hof")}
    if "--json" in sys.argv:
        print(json.dumps(result, indent=1))
    else:
        for edition, rows in result.items():
            print("%s: %d addresses, layout differs in %d bodies, code in %d" % (
                edition, len(rows["addresses"]), len(rows["layout"]), len(rows["differs"])))
            for name in ("layout", "differs"):
                for a, v in rows[name].items():
                    print("  %s %s %s" % (name, a, v))
        print("%-10s %-10s %-10s" % ("toe", "vanilla", "hof"))
        for a in source_addresses():
            print("%-10s %-10s %-10s" % (a, *(result[e]["addresses"].get(a, "MISSING") for e in ("vanilla", "hof"))))
