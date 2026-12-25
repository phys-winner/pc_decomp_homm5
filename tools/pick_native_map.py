"""What android/host/pick_native.c (the ray pick over a scene's octree, 0x00A91270) relies on in Heroes V 1.6 and
Hammers of Fate 2.1, proven from the three images (tools/code_identity.py).

  functions   the pick, its tree walk, its object list and its arithmetic are the same machine code in all three; the
              freshness check inside the bounds getter (0x008F1DC0, with 0x00578A90 inlined in 1.6 and 2.1) is another
              compilation, the same in those two: its instructions are pinned (GETTER_CHECK) and were read for the port
  vtables     CGScene slot 0x60 is the pick, CVBCombiner slot 0x24 the getter, CPerMaterialCombiner slot 0x1C the
              one-byte question 0x00C68520
  constants   the floats the kernel has as literals (CONSTANTS), byte for byte
  classes     every class with the base ISomePart has it, and CObjectBase, once, at offset 0, without virtual or
              multiple inheritance, so __RTDynamicCast(part, 0, CObjectBase, ISomePart, 0) gives the part itself

    python -X utf8 tools/pick_native_map.py [--check | --map EDITION]

--check proves all of it and compares config/<edition>.patches.json; --map prints an edition's entries for it."""
import hashlib
import json
import struct
import sys

from code_identity import Mismatch, ROOT, check_contract, compare_function, direct_target, host_addresses, image, instruction_text, merge

RELATIVE = "android/host/pick_native.c"
PICK = 0x00A91270
SEEDS = {"vanilla": 0x00AE00D0, "hof": 0x00BFA8C0}
# reached from the pick, the same machine code
SAME = [0x00A8FD00, 0x00A8FA20, 0x00A92CA0, 0x00468F60, 0x004737E0, 0x00A8BC80, 0x00A38680, 0x00A38570, 0x00A952C0,
        0x00964BB0, 0x00A8C540, 0x00C695F0, 0x00B6C890, 0x00A94840]
GETTER, GETTER_CHECK, NEEDS = 0x008F1DA0, 0x008F1DC0, 0x00C68520
FRESH = 0x00578A90                          # one source of the getter: refreshed by stamp, its version compared
GETTER_CHECK_TEXT = "d6ec26f6fd650d89"      # SHA-256/64 of 1.6's and 2.1's instructions (addresses out)
TYPE_SOURCE, TYPE_PART, TICK = 0x00F272C0, 0x00F45F9C, 0x00F482AC
CONSTANTS = {0x00E0AB70: struct.pack("<f", 0.5), 0x00E11BB8: struct.pack("<f", 0.25), 0x00E11BC0: struct.pack("<d", 3.0),
             0x00E0BE10: struct.pack("<f", 0.0), 0x00E0A7E4: struct.pack("<f", 1.0),
             0x00E12EF8: struct.pack("<I", 0x2B8CBCCC), 0x00E12EF4: struct.pack("<I", 0x179ABE15)}
NOT_ADDRESSES = set()


def vtables(im, name):
    """The vtables of a class: a complete object locator names it, a vtable is what follows a pointer to one."""
    found = []
    for site in im.relocations:
        locator = im.u32(site)
        if locator & 3 or not im.in_image(locator) or not im.in_image(locator + 19) or locator + 12 not in im.relocations:
            continue
        kind = im.u32(locator + 12)
        if im.u32(locator) == 0 and im.in_image(kind + 8) and im.read(kind + 8, 3) == b".?A" and im.type_name(kind) == name:
            found.append(site + 4)
    return sorted(found)


def one_vtable(im, name):
    tables = [v for v in vtables(im, name) if im.u32(im.u32(v - 4) + 4) == 0]
    if len(tables) != 1:
        raise Mismatch(f"{im.edition}: {name} has {len(tables)} primary vtables")
    return tables[0]


def part_classes(im, source, target):
    """[(class, vtable)] of every complete class with the base `target`; stops unless its cast is the identity."""
    out, seen = [], set()
    for site in sorted(im.relocations):
        locator = im.u32(site)
        if locator & 3 or not im.in_image(locator) or not im.in_image(locator + 19) or locator + 12 not in im.relocations or \
                locator + 16 not in im.relocations or im.u32(locator) or im.read(im.u32(locator + 12) + 8, 3) != b".?A":
            continue
        name, hierarchy = im.type_name(im.u32(locator + 12)), im.u32(locator + 16)
        attributes, count, bases = im.u32(hierarchy + 4), im.u32(hierarchy + 8), im.u32(hierarchy + 12)
        rows = [struct.unpack("<IIiiiI", im.read(im.u32(bases + 4 * i), 24)) for i in range(count)]
        at = [i for i, r in enumerate(rows) if r[0] == target]
        if not at:
            continue
        origin = [i for i, r in enumerate(rows) if r[0] == source]
        plain = all(rows[i][2:6] == (0, -1, 0, 0) for i in at + origin)
        if attributes or im.u32(locator + 4) or im.u32(locator + 8) or len(at) != 1 or len(origin) != 1 or \
                origin[0] < at[0] or not plain:
            raise Mismatch(f"{im.edition}: the cast of {name} to ISomePart is not the identity")
        out.append((name, site + 4))
        seen.add(name)
    if not out:
        raise Mismatch(f"{im.edition}: no class with the base ISomePart")
    return out


def prove(edition):
    """The ToE -> edition map of pick_native.c, {"XXXXXXXX": "XXXXXXXX"}; raises Mismatch."""
    toe, other = image("toe"), image(edition)
    pairs, values, targets, done = {PICK: SEEDS[edition]}, {}, {}, set()
    getter = other.u32(one_vtable(other, ".?AVCVBCombiner@NGScene@@") + 0x24)
    needs = other.u32(one_vtable(other, ".?AVCPerMaterialCombiner@NGScene@@") + 0x1C)
    scene = [t for t in vtables(other, ".?AVCGScene@NGScene@@") if other.u32(t + 0x60) == SEEDS[edition]]
    if len(scene) != 1 or toe.u32(one_vtable(toe, ".?AVCVBCombiner@NGScene@@") + 0x24) != GETTER or \
            toe.u32(one_vtable(toe, ".?AVCPerMaterialCombiner@NGScene@@") + 0x1C) != NEEDS:
        raise Mismatch(f"{edition}: the vtables do not hold the pick, the getter and the question")
    pairs.update({GETTER: getter, NEEDS: needs})
    while True:
        ready = [a for a in pairs if a not in done]
        for a in ready:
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
        raise Mismatch(f"{edition}: not reached from the pick: {', '.join(missing)}")
    check = targets[GETTER_CHECK]
    insns = other.instructions(check)
    text = "\n".join(instruction_text(i, check, insns[-1].address + insns[-1].size, other.relocations) for i in insns)
    if hashlib.sha256(text.encode()).hexdigest()[:16] != GETTER_CHECK_TEXT:
        raise Mismatch(f"{edition}: the getter's freshness check is other code: "
                       + hashlib.sha256(text.encode()).hexdigest()[:16])
    inner = [t for t in (direct_target(i) for i in insns) if t and not check <= t < insns[-1].address + insns[-1].size]
    if len(set(inner)) != 1:
        raise Mismatch(f"{edition}: the getter's freshness check calls {len(set(inner))} functions")
    compare_function(toe, FRESH, other, inner[0])
    for a, expected in CONSTANTS.items():
        if a not in values or toe.initialized_bytes(a, len(expected)) != expected or \
                other.initialized_bytes(values[a], len(expected)) != expected:
            raise Mismatch(f"{edition}: the constant {a:08X} is not the kernel's literal")
    if toe.type_name(TYPE_SOURCE) != other.type_name(values[TYPE_SOURCE]) or \
            toe.type_name(TYPE_PART) != other.type_name(values[TYPE_PART]):
        raise Mismatch(f"{edition}: other types in the cast")
    for table in (values, targets):
        merge(pairs, table, "address")
    return {f"{k:08X}": f"{v:08X}" for k, v in sorted(pairs.items())}


def used():
    return host_addresses(ROOT / RELATIVE)


def entries(edition):
    """{"addresses": ..., "reference_addresses": [...]} for config/<edition>.patches.json."""
    toe = image("toe")
    proven = prove(edition)
    names = sorted(a for a in used() if toe.in_image(int(a, 16)) and a not in NOT_ADDRESSES)
    unknown = [a for a in names if a not in proven]
    if unknown:
        raise SystemExit("pick_native_map: no proof for " + ", ".join(unknown))
    return {"addresses": {a: proven[a] for a in names}, "reference_addresses": names}


def main():
    if sys.argv[1:2] == ["--map"]:
        print(json.dumps(entries(sys.argv[2]), indent=2))
        return 0
    for edition in ("toe", "vanilla", "hof"):
        im = image(edition)
        proven = {} if edition == "toe" else prove(edition)
        types = [int(proven.get(f"{t:08X}", f"{t:08X}"), 16) for t in (TYPE_SOURCE, TYPE_PART)]
        classes = part_classes(im, *types)
        line = f"{edition}: {len(classes)} part classes, each cast the identity"
        if proven:
            relied = check_contract(edition, RELATIVE, used(), proven, NOT_ADDRESSES, "pick_native_map") \
                if "--no-contract" not in sys.argv else used()
            line += f"; {len(proven)} addresses proven, {len(relied)} used"
        print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
