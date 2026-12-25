"""The Tribes of the East -> Heroes V 1.6 / Hammers of Fate 2.1 address map of android/host/particle_spawn_native.c
(the native particle spawn update 0x00B10030, NGScene::CParticleAnimator slot 8), proven on the machine code
(tools/code_identity.py), and the check that the legacy contracts map exactly the kernel's addresses to it.

  - the update: slot 8 of the NGScene::CParticleAnimator vtable (RTTI) in every edition, its only reference. The
    legacy update (the same in 1.6 and 2.1) is another compilation of ToE's: outside SPAWN_REGIONS it is the same
    machine code instruction by instruction (relocated dwords and outside branch targets paired, inner branches
    mapped across the regions), and the regions are pinned on both sides with what particle_spawn_native.c's
    HOMM5_LEGACY_UI branches do about them;
  - the callees the kernel runs natively (0x00B0FEA0, the smart-pointer accessors 0x004B7AA0/0x00C7E2F0, the
    push_backs 0x00B10630/0x004201A0) are the same machine code, but 2.1's 0x004201A0 (a pinned region); the effect
    object's 0x00B0FF00 is other code whose fast path, the only part run natively, is pinned on both sides;
  - the guest callees (the cast 0x00D119FC, delete 0x00879240, the growths 0x0041FD50/0x00B10580/0x009AB870: the
    record growth is the call 1.6/2.1 make where ToE calls 0x00585490, which makes it) are the same machine code;
  - the float constants are the same bytes, the cast's type descriptors the same RTTI names; the scene's frame
    counter 0x00F482AC (the kernel's prefetch history) is tools/particle_native_gen.py's (the particle builder
    reads it);
  - test-only pairs (the probe's stubs): the accessors' and 0x00B0FF00's building path's callees.

    python -X utf8 tools/particle_spawn_map.py [--check | --map EDITION]

--check proves 1.6 and 2.1 and checks config/{vanilla,hof}.patches.json (tests/test_particle_spawn_native.py runs
it); --map prints an edition's proof (JSON)."""
import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from code_identity import (Mismatch, check_contract as check_entries, compare_function, compare_regions,  # noqa: E402
                           direct_target, host_addresses, image, instruction_text, merge, _same_instruction)

KERNEL = ROOT / "android/host/particle_spawn_native.c"
KERNEL_RELATIVE = "android/host/particle_spawn_native.c"
LEGACY = ("vanilla", "hof")
TOOL = "particle_spawn_map"

CLASS = ".?AVCParticleAnimator@NGScene@@"
VTABLES = {"toe": 0x00E7B074, "vanilla": 0x00E3C024, "hof": 0x00DC8BC4}
SLOT = 8
# ToE's catalog splits the update at 0x00B10034 (a second entry); the lifted sub_00B10030 runs to 0x00B10385.
SPAWN_TOE_SIZE = 0x355

# (ToE start, ToE end, legacy start, legacy end) offsets, what the region is, and its instructions on both sides
# (code_identity.instruction_text: inner targets as offsets, relocated dwords as REL, outside targets as OUT).
SPAWN_REGIONS = (
    ((0x0A5, 0x0B6, 0x0A5, 0x0A7),
     "the resource's first read: ToE leaves the update when it is null and reads it once more before the wrap "
     "cell; 1.6/2.1 only skip the wrap cell (and go on with a null resource): the #ifndef around the goto done",
     ["+0x0a5 je +0x34d", "+0x0ab mov ecx, edi", "+0x0ad call OUT", "+0x0b2 test eax, eax", "+0x0b4 je +0xee"],
     ["+0x0a5 je +0xdf"]),
    ((0x1FF, 0x21D, 0x1F0, 0x20E),
     "the count limit (fx+0x60 when not negative, else the resource's +0x78) with EAX and ECX swapped: the limit's "
     "#ifdef",
     ["+0x1ff mov ecx, dword ptr [ebx + 0x60]", "+0x202 test ecx, ecx", "+0x204 mov eax, dword ptr [eax + 0x78]",
      "+0x207 mov dword ptr [esp + 0x18], eax", "+0x20b jl +0x213", "+0x20d mov dword ptr [esp + 0x18], ecx",
      "+0x211 mov eax, ecx", "+0x213 test eax, eax", "+0x215 je +0x21d", "+0x217 cmp esi, eax", "+0x219 jle +0x21d",
      "+0x21b mov esi, eax"],
     ["+0x1f0 mov ecx, dword ptr [eax + 0x78]", "+0x1f3 mov eax, dword ptr [ebx + 0x60]", "+0x1f6 test eax, eax",
      "+0x1f8 mov dword ptr [esp + 0x18], ecx", "+0x1fc jl +0x204", "+0x1fe mov dword ptr [esp + 0x18], eax",
      "+0x202 mov ecx, eax", "+0x204 test ecx, ecx", "+0x206 je +0x20e", "+0x208 cmp esi, ecx", "+0x20a jle +0x20e",
      "+0x20c mov esi, ecx"]),
    ((0x24F, 0x250, 0x240, 0x240), "an alignment nop (ToE only): nothing", ["+0x24f nop"], []),
    ((0x2C8, 0x2D1, 0x2B8, 0x2C3), "the record count, through EAX in 1.6/2.1: c.eax = count",
     ["+0x2c8 mov ebx, dword ptr [esp + 0x30]", "+0x2cc sub ebx, ebp", "+0x2ce sar ebx, 2"],
     ["+0x2b8 mov eax, dword ptr [esp + 0x30]", "+0x2bc sub eax, ebp", "+0x2be sar eax, 2", "+0x2c1 mov ebx, eax"]),
    ((0x2D5, 0x2D7, 0x2C7, 0x2D0), "the jump past the records loop (near in 1.6/2.1) and a three-byte nop: nothing",
     ["+0x2d5 jle +0x340"], ["+0x2c7 jle +0x368", "+0x2cd lea ecx, [ecx]"]),
    ((0x30D, 0x339, 0x306, 0x35D),
     "the instances' push_back: ToE calls 0x00585490 (&record pushed, EDX its address), 1.6/2.1 inline it and call "
     "its growth themselves: the legacy ps_push_record and the #ifndef around c.edx",
     ["+0x30d lea edx, [esp + 0x2c]", "+0x311 push edx", "+0x312 fadd dword ptr [REL]",
      "+0x318 fnstcw word ptr [esp + 0x14]", "+0x31c movzx eax, word ptr [esp + 0x14]", "+0x321 or ah, 0xc",
      "+0x324 mov dword ptr [esp + 0x24], eax", "+0x328 fldcw word ptr [esp + 0x24]",
      "+0x32c fistp dword ptr [esp + 0x38]", "+0x330 fldcw word ptr [esp + 0x14]", "+0x334 call OUT"],
     ["+0x306 fadd dword ptr [REL]", "+0x30c fnstcw word ptr [esp + 0x10]", "+0x310 movzx eax, word ptr [esp + 0x10]",
      "+0x315 or ah, 0xc", "+0x318 mov dword ptr [esp + 0x20], eax", "+0x31c fldcw word ptr [esp + 0x20]",
      "+0x320 mov eax, dword ptr [ecx + 4]", "+0x323 cmp eax, dword ptr [ecx + 8]",
      "+0x326 fistp dword ptr [esp + 0x34]", "+0x32a fldcw word ptr [esp + 0x10]", "+0x32e je +0x34e",
      "+0x330 test eax, eax", "+0x332 je +0x348", "+0x334 mov edx, dword ptr [esp + 0x2c]",
      "+0x338 mov dword ptr [eax], edx", "+0x33a mov edx, dword ptr [esp + 0x30]",
      "+0x33e mov dword ptr [eax + 4], edx", "+0x341 mov edx, dword ptr [esp + 0x34]",
      "+0x345 mov dword ptr [eax + 8], edx", "+0x348 add dword ptr [ecx + 4], 0xc", "+0x34c jmp +0x35d",
      "+0x34e push 1", "+0x350 push 1", "+0x352 lea edx, [esp + 0x34]", "+0x356 push edx", "+0x357 push eax",
      "+0x358 call OUT"]),
    ((0x33E, 0x340, 0x362, 0x368), "the records loop's back edge (near in 1.6/2.1): nothing",
     ["+0x33e jl +0x2d7"], ["+0x362 jl +0x2d0"]),
)
RECORD_PUSH = 0x00585490          # ToE's push_back in region 5, which calls the record growth
RECORD_GROWTH = 0x009AB870

# The callees the kernel runs natively: the same machine code, or other code in pinned regions (edition-specific).
NATIVE_CALLEES = ("00B0FEA0", "004B7AA0", "00C7E2F0", "00B10630", "004201A0")
CALLEE_REGIONS = {
    ("004201A0", "hof"): (((0x13, 0x19, 0x13, 0x1A),
                           "the end pointer: ToE adds in EAX and stores, 2.1 adds in memory and reads it back (the same "
                           "values: the stored value never lands on the vector's end slot)",
                           ["+0x013 add eax, 4", "+0x016 mov dword ptr [esi + 4], eax"],
                           ["+0x013 add dword ptr [esi + 4], 4", "+0x017 mov eax, dword ptr [esi + 4]"]),),
}
# 0x00B0FF00 (other code): its fast path (the effect object present and live: EAX it, ECX EDX kept, EBX EDI
# restored) is all the kernel runs natively; texts from the entry to the fast path's jump, and at its target.
LIVE = "00B0FF00"
LIVE_FAST = {
    "toe": (["push edi", "mov edi, ecx", "mov eax, dword ptr [edi + 0x14]", "test eax, eax", "je BUILD",
             "test byte ptr [eax + 7], 0x80", "je FAST"], ["pop edi", "ret"]),
    "legacy": (["push ebx", "push edi", "mov edi, ecx", "mov eax, dword ptr [edi + 0x14]", "xor ebx, ebx",
                "cmp eax, ebx", "je BUILD", "test byte ptr [eax + 7], 0x80", "je FAST"], ["pop edi", "pop ebx", "ret"]),
}
GUEST_CALLS = ("00D119FC", "00879240", "0041FD50", "00B10580", "009AB870")
CONSTANT_BYTES = {"00E0A7E4": 4, "00E0A7E8": 4, "00E0BE10": 4, "00E155AC": 4}
TYPE_NAMES = {"00F272C0": ".?AVCObjectBase@@", "00F745CC": ".?AVCStandardParticleEffect@NGScene@@"}
FRAME_STAMP = "00F482AC"
# The test's stubs for 0x00B0FF00's building path (the kernel calls that path as a guest call): found among the
# legacy 0x00B0FF00's call targets as the same machine code; the allocator is other code (found by its argument).
LIVE_CALLEES = ("00B109B0", "00475280", "00B10670", "008C61D0")
LIVE_ALLOCATOR = "00878FD0"
NOT_ADDRESSES = {}
# The small-block allocator's words the kernel's native growths and deletes use: paired along the fast paths at the
# heads of the allocation and of the free operator delete ends in (offsets below the limit). They are the same
# instructions in every edition but the owner flag's offset in the thread block (PS_HEAP_OWNER).
HEAP_HEADS = {LIVE_ALLOCATOR: 0x4F, "008790B0": 0x7F}
HEAP_OWNER = ("cmp dword ptr [eax + 4], 0", "cmp dword ptr [eax + 8], 0")


def _spawn(edition):
    """The update of an edition: slot 8 of its NGScene::CParticleAnimator vtable, and that slot its only reference."""
    img = image(edition)
    vtable = VTABLES[edition]
    if img.vtable_class(vtable) != CLASS:
        raise Mismatch(f"{edition}: {vtable:08X} is {img.vtable_class(vtable)}, not {CLASS}")
    spawn = img.u32(vtable + 4 * SLOT)
    if img.references(spawn) != [vtable + 4 * SLOT]:
        raise Mismatch(f"{edition}: {spawn:08X} is referenced from {[hex(r) for r in img.references(spawn)]}")
    return spawn


def _text(img, insns, start, end):
    return [instruction_text(i, start, end, img.relocations) for i in insns]


def _live_fast_path(img, address, pattern, edition):
    """The pinned fast path at the entry and at its jump's target."""
    insns = img.instructions(address)
    end = insns[-1].address + insns[-1].size
    head, tail = pattern
    got = []
    fast = None
    for insn, expected in zip(insns, head):
        text = instruction_text(insn, address, end, img.relocations)
        if expected in ("je BUILD", "je FAST"):
            if not text.startswith("je +"):
                raise Mismatch(f"{edition} {address:08X}: {text} is not {expected}")
            if expected == "je FAST":
                fast = direct_target(insn)
            got.append(expected)
        else:
            got.append(text)
    if got != head:
        raise Mismatch(f"{edition} {address:08X}: the fast path is {got}")
    at = [i for i in insns if i.address >= fast][:len(tail)]
    if _text(img, at, address, end) != tail:
        raise Mismatch(f"{edition} {address:08X}: the fast path's exit is {_text(img, at, address, end)}")


def _check_regions(details, regions, edition, what):
    for (offsets, _, toe_text, legacy_text), (toe_side, legacy_side) in zip(regions, details):
        if toe_side["text"] != toe_text or legacy_side["text"] != legacy_text:
            raise Mismatch(f"{edition} {what}: region {offsets} changed: {toe_side['text']} / {legacy_side['text']}")


def _heap_words(toe, other, addresses):
    """The allocator's words, paired along the fast paths at the heads of its two functions."""
    values = {}
    for (name, limit), b in zip(HEAP_HEADS.items(), addresses):
        a = int(name, 16)
        heads = [[i for i in img.instructions(start) if i.address - start < limit]
                 for img, start in ((toe, a), (other, b))]
        if [i.size for i in heads[0]] != [i.size for i in heads[1]]:
            raise Mismatch(f"{name}/{b:08X}: the fast path is other code")
        owners, outside = 0, {}
        for x, y in zip(*heads):
            texts = (f"{x.mnemonic} {x.op_str}", f"{y.mnemonic} {y.op_str}")
            if texts == HEAP_OWNER:
                owners += 1
                continue
            _same_instruction(toe, x, other, y, lambda t: t - a + b if a <= t < a + limit else None, values, outside)
        if owners != 1:
            raise Mismatch(f"{name}/{b:08X}: {owners} owner checks in the fast path")
    return values


def prove(edition):
    """{"functions", "values", "targets", "map": ToE -> edition ("XXXXXXXX"), "callees": verdicts, "regions"}"""
    toe, other = image("toe"), image(edition)
    spawn_toe, spawn = _spawn("toe"), _spawn(edition)
    regions = [offsets for offsets, *_ in SPAWN_REGIONS]
    values, targets, details = compare_regions(toe, spawn_toe, other, spawn, regions, size_a=SPAWN_TOE_SIZE)
    _check_regions(details, SPAWN_REGIONS, edition, "update")
    functions = {spawn_toe: spawn}
    # region 1's read is ToE's accessor (paired outside); region 5: the constant 1, and the record growth
    if details[0][0]["outside"] != [0x004B7AA0] or 0x004B7AA0 not in targets:
        raise Mismatch(f"{edition}: region 1's call is not the resource accessor")
    merge(values, dict(zip(details[5][0]["relocated"], details[5][1]["relocated"])), "relocated value")
    pushes = [direct_target(i) for i in toe.instructions(RECORD_PUSH) if direct_target(i) is not None]
    if details[5][0]["outside"] != [RECORD_PUSH] or RECORD_GROWTH not in pushes or len(details[5][1]["outside"]) != 1:
        raise Mismatch(f"{edition}: region 5 is not the instances' push_back")
    merge(targets, {RECORD_GROWTH: details[5][1]["outside"][0]}, "branch target")
    verdicts = {}
    for name in NATIVE_CALLEES:
        a = int(name, 16)
        b = targets[a]
        functions[a] = b
        callee_regions = CALLEE_REGIONS.get((name, edition))
        if callee_regions:
            v, t, d = compare_regions(toe, a, other, b, [offsets for offsets, *_ in callee_regions])
            _check_regions(d, callee_regions, edition, name)
            verdicts[name] = "pinned regions: " + "; ".join(what for _, what, *_ in callee_regions)
        else:
            v, t = compare_function(toe, a, other, b)
            verdicts[name] = "identical"
        merge(values, v, "relocated value")
        merge(targets, t, "branch target")
    functions[int(LIVE, 16)] = targets[int(LIVE, 16)]
    _live_fast_path(toe, int(LIVE, 16), LIVE_FAST["toe"], "toe")
    _live_fast_path(other, targets[int(LIVE, 16)], LIVE_FAST["legacy"], edition)
    verdicts[LIVE] = "other code; the fast path pinned on both sides"
    for name in GUEST_CALLS:
        a = int(name, 16)
        v, t = compare_function(toe, a, other, targets[a])
        merge(values, v, "relocated value")
        merge(targets, t, "branch target")
        verdicts[name] = "identical"
    for name, size in CONSTANT_BYTES.items():
        if toe.initialized_bytes(int(name, 16), size) != other.initialized_bytes(values[int(name, 16)], size):
            raise Mismatch(f"{edition}: the constant {name} differs")
    for name, expected in TYPE_NAMES.items():
        a = int(name, 16)
        if toe.type_name(a) != expected or other.type_name(values[a]) != expected:
            raise Mismatch(f"{edition}: the type descriptor {name} is not {expected}")
    from particle_native_gen import prove as prove_builder
    stamp = prove_builder(edition)["map"][FRAME_STAMP]
    merge(values, {int(FRAME_STAMP, 16): int(stamp, 16)}, "relocated value")
    # the test's stubs: 0x00B0FF00's building path's callees
    live_calls = [direct_target(i) for i in other.instructions(targets[int(LIVE, 16)])
                  if i.mnemonic == "call" and direct_target(i) is not None]
    for name in LIVE_CALLEES:
        a = int(name, 16)
        found = []
        for b in sorted(set(live_calls)):
            try:
                v, t = compare_function(toe, a, other, b)
                found.append((b, v, t))
            except Mismatch:
                pass
        if len(found) != 1:
            raise Mismatch(f"{edition}: {name} is not exactly one callee of {LIVE}'s legacy counterpart: {found}")
        b, v, t = found[0]
        merge(targets, {a: b}, "branch target")
        merge(values, v, "relocated value")
        verdicts[name] = "identical (0x00B0FF00's building path)"
    allocators = []
    for img, address in ((toe, int(LIVE, 16)), (other, targets[int(LIVE, 16)])):
        insns = img.instructions(address)
        allocators.append([direct_target(insns[k + 1]) for k in range(len(insns) - 1)
                           if f"{insns[k].mnemonic} {insns[k].op_str}" == "push 0xc8" and insns[k + 1].mnemonic == "call"])
    if allocators[0] != [int(LIVE_ALLOCATOR, 16)] or len(allocators[1]) != 1:
        raise Mismatch(f"{edition}: the effect allocator is not one call after push 0xc8: {allocators}")
    merge(targets, {int(LIVE_ALLOCATOR, 16): allocators[1][0]}, "branch target")
    verdicts[LIVE_ALLOCATOR] = "other code (0x00B0FF00's building path's allocator, push 0xc8)"
    heap = _heap_words(toe, other, [targets[int(name, 16)] for name in HEAP_HEADS])
    merge(values, heap, "relocated value")
    verdicts["the allocator's fast paths"] = f"the same but the owner flag's offset, {len(heap)} words"
    pairs = {}
    for table in (functions, values, targets):
        merge(pairs, table, "address")
    text = lambda table: {f"{k:08X}": f"{v:08X}" for k, v in sorted(table.items())}
    return {"functions": text(functions), "values": text(values), "targets": text(targets), "map": text(pairs),
            "callees": verdicts, "regions": [what for _, what, *_ in SPAWN_REGIONS]}


def kernel_addresses():
    return host_addresses(KERNEL)


def check_contract(edition, proof):
    return check_entries(edition, KERNEL_RELATIVE, kernel_addresses(), proof["map"], NOT_ADDRESSES, TOOL)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--map", choices=LEGACY)
    args = parser.parse_args()
    if args.map:
        proof = prove(args.map)
        proof["kernel"] = {a: proof["map"][a] for a in sorted(kernel_addresses()) if a in proof["map"]}
        print(json.dumps(proof, indent=2))
        return 0
    for edition in LEGACY:
        try:
            proof = prove(edition)
        except Mismatch as error:
            print(f"{TOOL}: {edition}: {error}")
            return 1
        relied = check_contract(edition, proof)
        print(f"{edition}: the update matches ToE's outside {len(SPAWN_REGIONS)} pinned regions, "
              f"{sum(v == 'identical' for v in proof['callees'].values())} callees identical, {len(proof['map'])} "
              f"addresses proven; config/{edition}.patches.json maps particle_spawn_native.c's {len(relied)} addresses "
              f"as proven")
    return 0


if __name__ == "__main__":
    sys.exit(main())
