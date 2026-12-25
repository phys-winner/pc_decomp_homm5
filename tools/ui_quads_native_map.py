"""What android/host/ui_quads_native.c (the interface's quads, 0x00C1C100) relies on in Heroes V 1.6 and Hammers of
Fate 2.1, proven from the three images (tools/code_identity.py).

  functions   C2DScene slot 0x20 and everything the kernel does itself is the same machine code in all three
  vtables     the slot holds it in each edition; CTexture (+8) slot 0 is the mark "used in this frame", the same code too;
              CPerMaterialCombiner slot 0x1C is the one-byte question
  constants   the floats the kernel has as literals (CONSTANTS), byte for byte

    python -X utf8 tools/ui_quads_native_map.py [--check [--no-contract] | --map EDITION]

--check proves all of it and compares config/<edition>.patches.json; --map prints an edition's entries for it."""
import json
import struct
import sys

from code_identity import Mismatch, ROOT, check_contract, compare_function, host_addresses, image, merge
from pick_native_map import one_vtable, vtables

RELATIVE = "android/host/ui_quads_native.c"
QUADS = 0x00C1C100
SEEDS = {"vanilla": 0x00BBC4B0, "hof": 0x00498B60}
SAME = [0x00B0FDC0, 0x00B0FBB0, 0x00A47580, 0x00A47260, 0x00A466B0, 0x00A47100, 0x00A46F80, 0x00465610, 0x00465640, 0x00C31860,
        0x00500190, 0x009ACFC0, 0x009AD090, 0x00A47CF0, 0x00C2FE30, 0x00CB0D60]
TOUCH, NEEDS = 0x00C38BC0, 0x00C68520
CONSTANTS = {0x00E0BE10: 0.0, 0x00E0AB70: 0.5, 0x00E0A7E4: 1.0, 0x00E6F464: 998.0, 0x00E2F79C: 8.0}


def slots(im):
    """(the quads, the texture's mark, the question) by the vtables."""
    scene = [v for v in vtables(im, ".?AVC2DScene@NGScene@@") if im.u32(im.u32(v - 4) + 4) == 0]
    texture = [v for v in vtables(im, ".?AVCTexture@NGfx@@") if im.u32(im.u32(v - 4) + 4) == 8]
    if len(scene) != 1 or len(texture) != 1:
        raise Mismatch(f"{im.edition}: {len(scene)} C2DScene and {len(texture)} CTexture vtables")
    return im.u32(scene[0] + 0x20), im.u32(texture[0]), im.u32(one_vtable(im, ".?AVCPerMaterialCombiner@NGScene@@") + 0x1C)


def prove(edition):
    """The ToE -> edition map of ui_quads_native.c, {"XXXXXXXX": "XXXXXXXX"}; raises Mismatch."""
    toe, other = image("toe"), image(edition)
    if slots(toe) != (QUADS, TOUCH, NEEDS) or slots(other)[0] != SEEDS[edition]:
        raise Mismatch(f"{edition}: the vtables do not hold the quads, the mark and the question")
    pairs, values, targets, done = dict(zip((QUADS, TOUCH, NEEDS), slots(other))), {}, {}, set()
    while True:
        for a in [a for a in pairs if a not in done]:
            v, t = compare_function(toe, a, other, pairs[a])
            merge(values, v, "relocated value")
            merge(targets, t, "branch target")
            done.add(a)
        more = {a: targets[a] for a in SAME if a in targets and a not in pairs}
        if not more:
            break
        pairs.update(more)
    missing = [f"{a:08X}" for a in SAME if a not in pairs]
    if missing:
        raise Mismatch(f"{edition}: not reached from the quads: {', '.join(missing)}")
    for a, number in CONSTANTS.items():
        expected = struct.pack("<f", number)
        if a not in values or toe.initialized_bytes(a, 4) != expected or other.initialized_bytes(values[a], 4) != expected:
            raise Mismatch(f"{edition}: the constant {a:08X} is not {number}")
    for table in (values, targets):
        merge(pairs, table, "address")
    return {f"{k:08X}": f"{v:08X}" for k, v in sorted(pairs.items())}


def used():
    return host_addresses(ROOT / RELATIVE)


def entries(edition):
    """{"addresses": ..., "reference_addresses": [...]} for config/<edition>.patches.json."""
    toe, proven = image("toe"), prove(edition)
    names = sorted(a for a in used() if toe.in_image(int(a, 16)))
    unknown = [a for a in names if a not in proven]
    if unknown:
        raise SystemExit("ui_quads_native_map: no proof for " + ", ".join(unknown))
    return {"addresses": {a: proven[a] for a in names}, "reference_addresses": names}


def main():
    if sys.argv[1:2] == ["--map"]:
        print(json.dumps(entries(sys.argv[2]), indent=2))
        return 0
    for edition in ("vanilla", "hof"):
        proven = prove(edition)
        relied = check_contract(edition, RELATIVE, used(), proven, set(), "ui_quads_native_map") if "--no-contract" not in sys.argv else entries(edition)["reference_addresses"]
        print(f"{edition}: {len(proven)} addresses proven, {len(relied)} used")
    return 0


if __name__ == "__main__":
    sys.exit(main())
