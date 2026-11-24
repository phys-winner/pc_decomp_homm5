"""Machine code of Tribes of the East's H5_Game.exe against Heroes V 1.6's and Hammers of Fate 2.1's: the proofs behind
the address maps of native ports that run in all three engines (tools/particle_native_gen.py for
android/host/particle_native.c, tools/particle_spawn_map.py for android/host/particle_spawn_native.c).

  compare_function   the same machine code: instruction by instruction the same instruction, a base relocation at
                     the same offsets on both sides (the relocated dwords paired), direct branches inside at the
                     same offsets, outside targets paired, every other byte equal;
  compare_regions    two compilations of the same source that differ only in listed regions: outside them the
                     instructions correspond one to one as above (inner branch targets mapped across the regions),
                     the regions are returned with their instructions for the caller to pin;
  check_contract     a legacy contract's `addresses` / `reference_addresses` of a host file against a proven map.

The images are generated/<edition>/input/H5_Game.exe (the rebased image the generated code was lifted from), the
function sizes the catalogs' (tools/lift_homm5.py:catalog)."""
import json
import re
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class Mismatch(Exception):
    pass


class Image:
    """An edition's H5_Game.exe: its memory image, base relocations, initialized ranges and catalog sizes."""

    def __init__(self, edition):
        import pefile
        from editions import generated_root
        pe = pefile.PE(str(generated_root(edition) / "input/H5_Game.exe"), fast_load=True)
        pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_BASERELOC"]])
        self.edition = edition
        self.base, self.size = pe.OPTIONAL_HEADER.ImageBase, pe.OPTIONAL_HEADER.SizeOfImage
        self.relocations = {self.base + entry.rva for block in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", ())
                            for entry in block.entries if entry.type == 3}
        self.memory = pe.get_memory_mapped_image()
        self.initialized = [(self.base + s.VirtualAddress, self.base + s.VirtualAddress + s.SizeOfRawData)
                            for s in pe.sections]
        catalog = (ROOT / "config/game.catalog.json" if edition == "toe" else
                   generated_root(edition) / "catalog/game.catalog.json")
        self.sizes = {f["address"]: f["size"] for f in json.loads(catalog.read_text(encoding="utf-8"))["functions"]}

    def read(self, va, size):
        return self.memory[va - self.base:va - self.base + size]

    def u32(self, va):
        return struct.unpack_from("<I", self.memory, va - self.base)[0]

    def in_image(self, value):
        return self.base <= value < self.base + self.size

    def initialized_bytes(self, va, size):
        if not any(start <= va and va + size <= end for start, end in self.initialized):
            raise Mismatch(f"{self.edition} {va:08X}: not initialized data")
        return self.read(va, size)

    def instructions(self, va, size=None):
        """A function's instructions (a linear sweep that must cover it; the catalog's size unless given), its int3
        padding dropped."""
        import capstone
        size = self.sizes.get(va) if size is None else size
        if size is None:
            raise Mismatch(f"{self.edition} {va:08X}: not a function of the catalog")
        disassembler = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        disassembler.detail = True
        insns = list(disassembler.disasm(self.read(va, size), va))
        if sum(insn.size for insn in insns) != size:
            raise Mismatch(f"{self.edition} {va:08X}: the linear sweep does not cover the function")
        while insns and insns[-1].mnemonic == "int3":
            insns.pop()
        return insns

    def relocated_values(self, start, end):
        """The relocated dwords in [start, end)."""
        return {self.u32(site) for site in self.relocations if start <= site < end}

    def type_name(self, descriptor):
        """The decorated name of an RTTI type descriptor (its string at +8)."""
        raw = self.read(descriptor + 8, 256)
        return raw.split(b"\0")[0].decode("latin-1")

    def vtable_class(self, vtable):
        """The class of a vtable: its complete object locator (the dword before it) -> type descriptor (+12)."""
        return self.type_name(self.u32(self.u32(vtable - 4) + 12))

    def references(self, value):
        """The relocated dwords that hold `value`."""
        return sorted(site for site in self.relocations if self.u32(site) == value)


_images = {}


def image(edition):
    if edition not in _images:
        _images[edition] = Image(edition)
    return _images[edition]


def direct_target(insn):
    """The target of a direct call/jump/jcc, else None."""
    import capstone
    if (insn.group(capstone.CS_GRP_JUMP) or insn.group(capstone.CS_GRP_CALL)) and insn.operands and \
            insn.operands[0].type == capstone.x86.X86_OP_IMM:
        return insn.operands[0].imm
    return None


def _same_instruction(toe, x, other, y, inner, values, targets):
    """x (ToE) and y the same instruction: relocations at the same offsets (paired), a direct branch to the mapped
    inner target (inner(target) -> the other side's target or None when the target is outside) or to a paired
    outside target, every other byte equal."""
    if x.size != y.size or x.mnemonic != y.mnemonic:
        raise Mismatch(f"{x.address:08X}/{y.address:08X}: {x.mnemonic} {x.op_str} / {y.mnemonic} {y.op_str}")
    free = [True] * x.size
    for k in range(x.size - 3):
        ra, rb = x.address + k in toe.relocations, y.address + k in other.relocations
        if ra != rb:
            raise Mismatch(f"{x.address:08X}+{k}: a relocation on one side only")
        if ra:
            u, v = struct.unpack_from("<I", x.bytes, k)[0], struct.unpack_from("<I", y.bytes, k)[0]
            if values.setdefault(u, v) != v:
                raise Mismatch(f"{u:08X} relocated to {values[u]:08X} and {v:08X}")
            free[k:k + 4] = [False] * 4
    ta = direct_target(x)
    if ta is not None:
        tb = direct_target(y)
        mapped = inner(ta)
        if mapped is not None:
            if tb != mapped:
                raise Mismatch(f"{x.address:08X}: the inner branch target {tb:08X} is not {mapped:08X}")
        elif targets.setdefault(ta, tb) != tb:
            raise Mismatch(f"target {ta:08X} paired with {targets[ta]:08X} and {tb:08X}")
        width = 4 if x.size >= 5 else 1
        free[x.size - width:] = [False] * width
    for k in range(x.size):
        if free[k] and x.bytes[k] != y.bytes[k]:
            raise Mismatch(f"{x.address:08X}: byte +{k} differs ({x.mnemonic} {x.op_str} / {y.mnemonic} {y.op_str})")


def compare_function(toe, a, other, b, size_a=None, size_b=None):
    """ToE's function at a and the other edition's at b are the same machine code. Returns (values, targets) or
    raises Mismatch."""
    ia, ib = toe.instructions(a, size_a), other.instructions(b, size_b)
    if [i.size for i in ia] != [i.size for i in ib]:
        raise Mismatch(f"{a:08X}/{b:08X}: other instructions ({len(ia)}/{len(ib)})")
    end_a = ia[-1].address + ia[-1].size if ia else a
    inner = lambda t: t - a + b if a <= t < end_a else None
    values, targets = {}, {}
    for x, y in zip(ia, ib):
        if y.address - b != x.address - a:
            raise Mismatch(f"{x.address:08X}/{y.address:08X}: misaligned")
        _same_instruction(toe, x, other, y, inner, values, targets)
    return values, targets


def instruction_text(insn, start, end, relocations):
    """An instruction as pinned text: inner branch targets as +offset, relocated dwords as REL."""
    target = direct_target(insn)
    if target is not None:
        return f"{insn.mnemonic} " + (f"+{target - start:#x}" if start <= target < end else "OUT")
    text = f"{insn.mnemonic} {insn.op_str}".strip()
    for k in range(insn.size - 3):
        if insn.address + k in relocations:
            text = text.replace(f"{struct.unpack_from('<I', insn.bytes, k)[0]:#x}", "REL")
    return text


def compare_regions(toe, a, other, b, regions, size_a=None, size_b=None):
    """Two compilations of one function that differ only inside `regions` ((ToE start, ToE end, other start, other
    end) offsets, in order): outside them the instructions correspond one to one and are the same instruction, inner
    branch targets mapped across the regions (a target inside a region must be its start). Returns (values,
    targets, details): details per region the instruction texts of both sides, their relocated dwords and their
    outside branch targets, in order, for the caller to pin and pair."""
    ia, ib = toe.instructions(a, size_a), other.instructions(b, size_b)
    end_a, end_b = ia[-1].address + ia[-1].size, ib[-1].address + ib[-1].size

    def offset_map(t):
        """ToE offset -> the other's: shifted as the last region before it shifts the code; a region's start maps to
        the other side's start; inside a region: None."""
        delta = 0
        for sa, ea, sb, eb in regions:
            if t < sa:
                break
            if sa < ea and t == sa:
                return sb
            if t < ea:
                return None
            delta = eb - ea
        return t + delta

    def inner(t):
        if not a <= t < end_a:
            return None
        mapped = offset_map(t - a)
        if mapped is None:
            raise Mismatch(f"a branch into region of {t:08X}")
        return b + mapped

    def inside(offset, side):
        for sa, ea, sb, eb in regions:
            lo, hi = (sa, ea) if side == 0 else (sb, eb)
            if lo <= offset < hi:
                return True
        return False

    outside_a = [x for x in ia if not inside(x.address - a, 0)]
    outside_b = [y for y in ib if not inside(y.address - b, 1)]
    if len(outside_a) != len(outside_b):
        raise Mismatch(f"{a:08X}/{b:08X}: {len(outside_a)}/{len(outside_b)} instructions outside the regions")
    values, targets = {}, {}
    for x, y in zip(outside_a, outside_b):
        if offset_map(x.address - a) != y.address - b:
            raise Mismatch(f"{x.address:08X}/{y.address:08X}: misaligned outside the regions")
        _same_instruction(toe, x, other, y, inner, values, targets)
    details = []
    for sa, ea, sb, eb in regions:
        sides = []
        for img, insns, start, end, lo, hi in ((toe, ia, a, end_a, sa, ea), (other, ib, b, end_b, sb, eb)):
            chosen = [i for i in insns if lo <= i.address - start < hi]
            if sum(i.size for i in chosen) != hi - lo or (chosen and chosen[0].address - start != lo):
                raise Mismatch(f"{img.edition} {start:08X}: region +{lo:#x}..+{hi:#x} is not whole instructions")
            relocated = [struct.unpack_from("<I", i.bytes, k)[0] for i in chosen for k in range(i.size - 3)
                         if i.address + k in img.relocations]
            outside = [direct_target(i) for i in chosen
                       if direct_target(i) is not None and not start <= direct_target(i) < end]
            sides.append({"text": [f"+{i.address - start:#05x} " + instruction_text(i, start, end, img.relocations)
                                   for i in chosen], "relocated": relocated, "outside": outside})
        details.append(sides)
    return values, targets, details


def merge(into, pairs, what):
    for key, value in pairs.items():
        if into.setdefault(key, value) != value:
            raise Mismatch(f"{what} {key:08X} paired with {into[key]:08X} and {value:08X}")


def host_addresses(path):
    """The 8-digit 0x/sub_ literals of a host source's code as a legacy engine compiles it (the scan of
    port_patches.validate_native_inputs: the HOMM5_LEGACY_UI branch resolved, comments dropped)."""
    from port_patches import legacy_ui_branch
    text = legacy_ui_branch(Path(path).read_bytes().replace(b"\r\n", b"\n"), True).decode("utf-8")
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.S)
    return {m[1].upper() for m in re.finditer(r"(?:0x|sub_)([0-9A-Fa-f]{8})(?![0-9A-Fa-f])", code)}


def check_contract(edition, relative, used, proven, not_addresses, tool):
    """config/<edition>.patches.json maps exactly the addresses of `used` that `proven` covers (its
    reference_addresses of `relative`), each to its proven counterpart; any other in-image literal of the file must
    be a known non-address. Returns the mapped set; stops with a message naming `tool` otherwise."""
    from port_patches import load_contract
    toe, data = image("toe"), load_contract(edition)
    unknown = sorted(a for a in used if toe.in_image(int(a, 16)) and a not in proven and a not in not_addresses)
    if unknown:
        raise SystemExit(f"{tool}: {edition}: {relative} uses addresses no proof covers: " + ", ".join(unknown))
    relied = {a for a in used if a in proven}
    listed = set(data.get("reference_addresses", {}).get(relative, ()))
    if listed != relied:
        raise SystemExit(f"{tool}: {edition}: reference_addresses of {relative} must be exactly {sorted(relied)} "
                         f"(missing {sorted(relied - listed)}, extra {sorted(listed - relied)})")
    wrong = {a: (data["addresses"].get(a), proven[a]) for a in sorted(relied) if data["addresses"].get(a) != proven[a]}
    if wrong:
        raise SystemExit(f"{tool}: {edition}: contract addresses differ from the proof (contract, proof): "
                         + ", ".join(f"{a}: {c} {p}" for a, (c, p) in wrong.items()))
    return relied
