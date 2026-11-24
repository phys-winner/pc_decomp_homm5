"""Drop lifted DLL functions that no guest entry can reach.

The proof uses the PE export table, import table, base relocations and entry
point, the declared jump tables, and the lifted call graph (catalog calls_to
plus RECOMP_CALL / RECOMP_ITAIL / RECOMP_ICALL in the generated bodies). A
function is live when one of those, followed through direct calls, reaches it.

A relocation whose target lies inside the function that contains the site is
intra-function (a switch table or a label). It is not an edge and not a root.
Declared jump-table slots are ignored the same way, including tables that sit
outside the function. A data relocation to an entry is a root (vtables, CRT
lists). A code relocation to a different entry is an edge, and that entry is
address-taken. An open indirect call in a live function also reaches every
address-taken entry.

A function is deleted only when it is statically dead for every edition and
every engine profile counted it as zero. Anything a profile executed, or that
is missing from a zero list, stays. Survivors are compiled unchanged. Each
dead guest row in the engine dispatch table points at recomp_pruned_dispatch,
which logs the address and aborts.
"""
import bisect
import hashlib
import json
import re
import struct
import sys
from collections import defaultdict
from pathlib import Path

import pefile

ROOT = Path(__file__).resolve().parents[1]
MODULES = ("fmod", "msvcr71", "msvcp71", "zlib1", "libcurl", "zlibwapi")
EDITIONS = ("toe", "vanilla", "hof")
GUARD = "recomp_pruned_dispatch"
GUARD_REASON = "pruned guest address dispatched"

_FUNC = re.compile(rb"(?m)^void (sub_([0-9A-F]{8}))\(void\) \{")
_CLOSE = re.compile(rb"\n\}")
_CALL = re.compile(rb"RECOMP_CALL\(sub_([0-9A-F]{8})\)")
_ITAIL = re.compile(rb"RECOMP_ITAIL\((0x[0-9A-F]+u?|[^)]*)\)")
_ICALL = re.compile(rb"RECOMP_ICALL\((0x[0-9A-F]+u?|[^)]*)\)")
_ROW = re.compile(rb"\{(0x[0-9A-F]{8}u), sub_([0-9A-F]{8})\}")
_HOST_VA = re.compile(rb"\b(?:0x|sub_)([0-9A-Fa-f]{8})\b")
_INCLUDE = re.compile(rb'(?m)^#include[^\n]*\n')
_OVERRIDES = re.compile(rb"NATIVE_OVERRIDES = \((.*?)\)\n", re.S)


def close_live(roots, edges, open_indirect, address_taken):
    """Functions reached from roots. An open indirect call also reaches address_taken.

    `edges` maps a function to the entries it calls or tail-calls. `open_indirect`
    is the set of functions whose body has a non-constant indirect call or tail.
    `address_taken` is the set of entries a guest pointer can name (data
    relocations and code relocations that leave the owning function).
    """
    live = set()
    stack = [item for item in roots if item is not None]
    taken = False
    while stack:
        fn = stack.pop()
        if fn in live:
            continue
        live.add(fn)
        stack.extend(edges.get(fn, ()))
        if not taken and fn in open_indirect:
            taken = True
            stack.extend(address_taken)
    return live


def apply_profile_veto(dead, cold_names):
    """Keep a statically dead entry unless every edition profile counted it zero."""
    kept, vetoed = [], []
    cold_names = cold_names or set()
    for address in dead:
        if ("sub_%08X" % address) in cold_names:
            kept.append(address)
        else:
            vetoed.append(address)
    return kept, vetoed


def _span_end(text, start):
    close = _CLOSE.search(text, start)
    if close is None:
        return None
    end = close.end()
    if text[end:end + 1] == b"\r":
        end += 1
    if text[end:end + 1] == b"\n":
        end += 1
    return end


def function_spans(text):
    """(name, address, start, end) of each `void sub_XXXXXXXX` at column 0."""
    spans = []
    cursor = 0
    for match in _FUNC.finditer(text):
        if match.start() < cursor:
            continue
        end = _span_end(text, match.end())
        if end is None:
            break
        cursor = end
        spans.append((match.group(1).decode(), int(match.group(2), 16), match.start(), end))
    return spans


def prune_functions(text, dead_names):
    """Delete dead function definitions. Every other byte stays put."""
    dead_names = set(dead_names)
    if not dead_names or not text:
        return text
    pieces = []
    cursor = 0
    removed = 0
    for name, _addr, start, end in function_spans(text):
        if name not in dead_names:
            continue
        pieces.append(text[cursor:start])
        cursor = end
        removed += 1
    if not removed:
        return text
    pieces.append(text[cursor:])
    return b"".join(pieces)


def rewrite_dispatch(text, dead_addresses):
    """Point dead guest rows at the guard. Live rows stay byte-identical."""
    dead_addresses = set(dead_addresses)
    if not dead_addresses or b"recomp_dispatch_table" not in text:
        return text

    def replace(match):
        address = int(match.group(2), 16)
        if address not in dead_addresses or match.group(1)[2:10].upper() != match.group(2).upper():
            return match.group(0)
        return b"{%s, %s}" % (match.group(1), GUARD.encode())

    rewritten, count = _ROW.subn(replace, text)
    if not count or rewritten == text:
        return text
    declaration = b"extern void %s(void);\n" % GUARD.encode()
    if declaration in rewritten:
        return rewritten
    includes = list(_INCLUDE.finditer(rewritten))
    at = includes[-1].end() if includes else 0
    return rewritten[:at] + declaration + rewritten[at:]


def _generated(edition):
    base = ROOT / "generated"
    return base if edition == "toe" else base / edition


def _catalog(edition, module):
    if edition == "toe":
        path = ROOT / "config" / ("%s.catalog.json" % module)
        if path.is_file():
            return path
    return _generated(edition) / "catalog" / ("%s.catalog.json" % module)


def _image(edition, filename):
    return _generated(edition) / "input" / filename


def _module_filename(module):
    manifest = json.loads((ROOT / "config/modules.json").read_text(encoding="utf-8"))
    row = next(item for item in manifest if item["name"] == module)
    return row["file"], int(row["base"], 16)


def _jump_slots(module, image_base):
    """RVAs covered by a declared jump table."""
    path = ROOT / "config" / ("%s.jump-tables.json" % module)
    slots = set()
    if not path.is_file():
        return slots
    for row in json.loads(path.read_text(encoding="utf-8")):
        address = int(row["address"], 16)
        first, count = int(row["first_index"]), int(row["count"])
        for index in range(count):
            slots.add(address + (first + index) * 4 - image_base)
    return slots


def _read_u32(image, rva):
    if rva < 0 or rva + 4 > len(image):
        return None
    return struct.unpack_from("<I", image, rva)[0]


def _containing(sorted_entries, ends, va):
    """Entries whose body spans va. Ends are exclusive and parallel to sorted_entries."""
    index = bisect.bisect_right(sorted_entries, va)
    found = []
    for item in range(index - 1, -1, -1):
        if va < ends[item]:
            found.append(sorted_entries[item])
        elif sorted_entries[item] + 0x100000 < va:
            break
    return found


def _tightest(sorted_entries, ends, va):
    found = _containing(sorted_entries, ends, va)
    if not found:
        return None
    span = {addr: end for addr, end in zip(sorted_entries, ends)}
    return min(found, key=lambda item: span[item] - item)


def classify_reloc(rva, value, image_base, jump_slots, entry_set, sorted_entries, ends):
    """One HIGHLOW relocation: ignore, a data root, or a code edge.

    Jump-table slots and any target that stays inside the function holding the
    site are ignored. Other code sites are edges. A site in data is a root.
    """
    if value is None or rva in jump_slots:
        return ("ignore", None, ())
    owners = _containing(sorted_entries, ends, image_base + rva)
    spans = None
    if owners:
        spans = {addr: end for addr, end in zip(sorted_entries, ends)}
        if any(owner <= value < spans[owner] for owner in owners):
            return ("ignore", None, ())
    target = value if value in entry_set else _tightest(sorted_entries, ends, value)
    if target is None:
        return ("ignore", None, ())
    if owners:
        return ("edge", target, tuple(owners))
    return ("root", target, ())


def _pe_facts(path, entries, ends, sorted_entries, jump_slots):
    """Exports, entry, TLS, SAFESEH and relocations of one image.

    Returns roots, edges, address-taken, export name map, imports, image base,
    HIGHLOW reloc RVAs, export VAs.
    """
    pe = pefile.PE(data=path.read_bytes(), fast_load=True)
    pe.parse_data_directories(directories=[
        pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"],
        pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"],
        pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_BASERELOC"],
        pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_TLS"],
        pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG"],
        pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT"],
    ])
    image_base = pe.OPTIONAL_HEADER.ImageBase
    mapped = pe.get_memory_mapped_image()
    entry_set = set(entries)
    roots = set()
    edges = defaultdict(set)
    taken = set()
    reloc_rvas = set()

    def as_entry(va):
        if va in entry_set:
            return [va]
        tight = _tightest(sorted_entries, ends, va)
        return [tight] if tight else []

    entry = image_base + pe.OPTIONAL_HEADER.AddressOfEntryPoint
    roots.update(as_entry(entry))
    export_names = {}
    export_vas = set()
    directory = getattr(pe, "DIRECTORY_ENTRY_EXPORT", None)
    if directory is not None:
        for symbol in directory.symbols:
            if not symbol.address or symbol.forwarder:
                continue
            va = image_base + symbol.address
            named = as_entry(va)
            roots.update(named)
            export_vas.update(named)
            if symbol.name and named:
                export_names[symbol.name.decode("ascii", "replace")] = named[0]
    tls = getattr(pe, "DIRECTORY_ENTRY_TLS", None)
    if tls is not None:
        struct_ = tls.struct
        callback = getattr(struct_, "AddressOfCallBacks", 0)
        while callback:
            target = _read_u32(mapped, callback - image_base)
            if not target:
                break
            roots.update(as_entry(target))
            callback += 4
    load = getattr(pe, "DIRECTORY_ENTRY_LOAD_CONFIG", None)
    if load is not None:
        table = getattr(load.struct, "SEHandlerTable", 0)
        count = getattr(load.struct, "SEHandlerCount", 0)
        for index in range(count or 0):
            rva = _read_u32(mapped, table - image_base + index * 4)
            if rva:
                roots.update(as_entry(image_base + rva))
    imports = []
    for kind in ("DIRECTORY_ENTRY_IMPORT", "DIRECTORY_ENTRY_DELAY_IMPORT"):
        for descriptor in getattr(pe, kind, []) or []:
            dll = descriptor.dll.decode("ascii", "replace").lower()
            for symbol in descriptor.imports:
                name = symbol.name.decode("ascii", "replace") if symbol.name else "#%d" % symbol.ordinal
                imports.append((dll, name))
    for reloc in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", []) or []:
        for item in reloc.entries:
            if item.type != 3:
                continue
            rva = item.rva
            reloc_rvas.add(rva)
            kind, target, owners = classify_reloc(
                rva, _read_u32(mapped, rva), image_base, jump_slots, entry_set, sorted_entries, ends)
            if kind == "ignore" or target is None:
                continue
            if kind == "root":
                roots.add(target)
            else:
                for owner in owners:
                    edges[owner].add(target)
            taken.add(target)
    pe.close()
    return roots, edges, taken, export_names, imports, image_base, reloc_rvas, export_vas


def _scan_calls(text, entry_set):
    """Direct edges and open-indirect sites from one generated translation unit."""
    edges = defaultdict(set)
    opened = set()
    eh = set()
    spans = function_spans(text)
    if not spans:
        return edges, opened, eh
    starts = [item[2] for item in spans]

    def owner(position):
        index = bisect.bisect_right(starts, position) - 1
        if index < 0 or position >= spans[index][3]:
            return None
        return spans[index][1]

    for match in _CALL.finditer(text):
        fn = owner(match.start())
        target = int(match.group(1), 16)
        if fn is not None and target in entry_set:
            edges[fn].add(target)
    for pattern in (_ITAIL, _ICALL):
        for match in pattern.finditer(text):
            fn = owner(match.start())
            if fn is None:
                continue
            operand = match.group(1)
            if operand.startswith(b"0x"):
                target = int(operand[2:].rstrip(b"uU"), 16)
                if target in entry_set:
                    edges[fn].add(target)
            else:
                opened.add(fn)
    for _name, address, start, end in spans:
        if b"RECOMP_EH_" in text[start:end]:
            eh.add(address)
    return edges, opened, eh


def _host_addresses():
    found = set()
    roots = [ROOT / "android", ROOT / "tools"]
    for base in roots:
        for path in base.rglob("*"):
            if not path.is_file() or path.suffix.lower() not in {".c", ".h", ".java", ".py", ".inc"}:
                continue
            if path.name == "reach_prune.py" or "build" in path.parts or "__pycache__" in path.parts:
                continue
            try:
                data = path.read_bytes()
            except OSError:
                continue
            for match in _HOST_VA.finditer(data):
                found.add(int(match.group(1), 16))
    return found


def _override_addresses():
    text = (ROOT / "tools/build_android.py").read_bytes()
    match = _OVERRIDES.search(text)
    if match is None:
        raise RuntimeError("NATIVE_OVERRIDES is missing from tools/build_android.py")
    return {int(item, 16) for item in re.findall(rb"sub_([0-9A-Fa-f]{8})", match.group(1))}


def _load_catalog(path):
    data = json.loads(path.read_text(encoding="utf-8"))
    functions = {}
    for row in data["functions"]:
        functions[row["address"]] = row
    return functions


def profile_cold_names():
    """sub_* names whose maximum counter is zero in every edition.

    A missing or empty profile yields an empty set, so nothing is pruned.
    """
    from dedup_transform import profile_path, zero_names
    sets = []
    parts = []
    for edition in EDITIONS:
        path = profile_path(ROOT, edition)
        if not path.is_file():
            return set(), "missing profile " + edition
        names = zero_names(path)
        parts.append("%s=%d" % (edition, len(names)))
        if not names:
            return set(), "empty zero list " + edition
        sets.append(names)
    cold = set.intersection(*sets)
    return cold, "intersection " + " ".join(parts) + " cold=%d" % len(cold)


def analyze_module(module, host_addresses=None, cold_names=None):
    """Live and dead entry addresses for one common DLL, unioned across editions."""
    filename, image_base_declared = _module_filename(module)
    if host_addresses is None:
        host_addresses = _host_addresses()
        host_addresses.update(_override_addresses())
    if cold_names is None:
        cold_names, cold_note = profile_cold_names()
    else:
        cold_note = "caller"
    per_edition = {}
    union_roots = set()
    union_edges = defaultdict(set)
    union_open = set()
    union_taken = set()
    union_eh = set()
    union_exports = set()
    entries = None
    common_addresses = None
    mismatch = []
    jump_proof = {}
    for edition in EDITIONS:
        catalog = _load_catalog(_catalog(edition, module))
        addresses = set(catalog)
        if entries is None:
            entries = catalog
            common_addresses = addresses
        else:
            if addresses != set(entries):
                mismatch.append(edition)
            common_addresses &= addresses
        sorted_entries = sorted(catalog)
        ends = [catalog[item]["end"] for item in sorted_entries]
        entry_set = set(sorted_entries)
        slots = _jump_slots(module, image_base_declared)
        print("reach %s %s functions=%d slots=%d" % (module, edition, len(catalog), len(slots)), file=sys.stderr, flush=True)
        roots, reloc_edges, taken, exports, imports, image_base, reloc_rvas, export_vas = _pe_facts(
            _image(edition, filename), entry_set, ends, sorted_entries, slots)
        if slots:
            jump_proof[edition] = {
                "slots": len(slots),
                "slots_that_are_relocs": len(slots & reloc_rvas),
                "image_base": image_base,
            }
        call_edges = defaultdict(set)
        for address, row in catalog.items():
            for target in row.get("calls_to") or ():
                if target in entry_set:
                    call_edges[address].add(target)
        opened, eh = set(), set()
        folder = _generated(edition) / ("%s-x86" % module)
        files = 0
        for source in sorted(folder.glob("*.c")):
            if source.name == "recomp_dispatch.c":
                continue
            files += 1
            more, more_open, more_eh = _scan_calls(source.read_bytes(), entry_set)
            for fn, targets in more.items():
                call_edges[fn].update(targets)
            opened.update(more_open)
            eh.update(more_eh)
        print("  scanned %d" % files, file=sys.stderr, flush=True)
        roots.update(address for address in host_addresses if address in entry_set)
        roots.update(eh)
        for fn, targets in reloc_edges.items():
            call_edges[fn].update(targets)
        for fn, targets in call_edges.items():
            union_edges[fn].update(targets)
        union_roots.update(roots)
        union_open.update(opened)
        union_taken.update(taken)
        union_eh.update(eh)
        union_exports.update(export_vas)
        per_edition[edition] = {
            "functions": len(catalog),
            "exports": len(exports),
            "imports": len(imports),
            "roots": len(roots),
            "open_indirect": len(opened),
            "eh": len(eh),
        }
    sorted_entries = sorted(entries)
    live = close_live(union_roots, union_edges, union_open, union_taken)
    static_dead = [item for item in sorted_entries if item in common_addresses and item not in live]
    dead, vetoed = apply_profile_veto(static_dead, cold_names)
    problems = []
    if mismatch:
        problems.append("catalog mismatch: " + ",".join(mismatch))
    for edition, proof in jump_proof.items():
        if proof["slots_that_are_relocs"] != proof["slots"]:
            problems.append("%s jump slots are not all relocs (%d/%d)" % (
                edition, proof["slots_that_are_relocs"], proof["slots"]))
        if proof["image_base"] != image_base_declared:
            problems.append("%s image base %x != modules.json" % (edition, proof["image_base"]))
    dead_set = set(dead)
    leaked = sorted(union_exports & dead_set)
    if leaked:
        problems.append("export in dead set: %d" % len(leaked))
    for fn, targets in union_edges.items():
        if fn not in live:
            continue
        hit = targets & dead_set
        if hit:
            problems.append("live %08X calls dead %08X" % (fn, min(hit)))
            break
    if problems:
        dead = []
    kind_dead = defaultdict(int)
    x86_bytes = 0
    for item in dead:
        kind_dead[entries[item].get("entry_kind", "start")] += 1
        x86_bytes += entries[item]["size"]
    return {
        "module": module,
        "functions": len(entries),
        "live": len(live),
        "static_dead": len(static_dead),
        "profile_vetoed": len(vetoed),
        "dead": len(dead),
        "dead_addresses": dead,
        "dead_by_kind": dict(kind_dead),
        "dead_x86_bytes_sum": x86_bytes,
        "editions": per_edition,
        "address_taken": len(union_taken),
        "open_indirect": len(union_open),
        "eh_roots": len(union_eh),
        "problems": problems,
        "profile_veto": cold_note,
        "jump_slots": jump_proof,
    }


def analyze_common(modules=MODULES, cold_names=None, cold_note=None):
    host = _host_addresses()
    host.update(_override_addresses())
    if cold_names is None:
        cold_names, cold_note = profile_cold_names()
        print("profile", cold_note, file=sys.stderr, flush=True)
    reports = [analyze_module(module, host, cold_names) for module in modules]
    dead = [address for report in reports for address in report["dead_addresses"]]
    return {
        "modules": reports,
        "dead_addresses": dead,
        "dead": len(dead),
        "profile_veto": cold_note,
        "profile_cold": len(cold_names),
    }


def dead_name_set(report):
    return {"sub_%08X" % address for address in report["dead_addresses"]}


def prune_generated(text, module, report=None):
    """Transformed bytes for one common TU. Other modules pass through."""
    if module not in MODULES:
        return text
    if report is None:
        report = _cached_report()
    names = set()
    for row in report["modules"]:
        if row["module"] == module:
            names = {"sub_%08X" % address for address in row["dead_addresses"]}
            break
    return prune_functions(text, names)


def rewrite_generated_dispatch(text, report=None):
    if report is None:
        report = _cached_report()
    return rewrite_dispatch(text, set(report["dead_addresses"]))


def _sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.digest()


def _input_digest():
    digest = hashlib.sha256()
    digest.update(Path(__file__).read_bytes().replace(b"\r\n", b"\n"))
    for edition in EDITIONS:
        for module in MODULES:
            for path in (_catalog(edition, module), _image(edition, _module_filename(module)[0])):
                digest.update(str(path.relative_to(ROOT)).encode())
                digest.update(_sha256_file(path))
    for module in MODULES:
        jump = ROOT / "config" / ("%s.jump-tables.json" % module)
        if jump.is_file():
            digest.update(module.encode())
            digest.update(_sha256_file(jump))
    from dedup_transform import profile_path
    for edition in EDITIONS:
        path = profile_path(ROOT, edition)
        digest.update(edition.encode())
        if path.is_file():
            digest.update(_sha256_file(path))
        else:
            digest.update(b"missing")
    for base in (ROOT / "android", ROOT / "tools"):
        for path in sorted(base.rglob("*")):
            if not path.is_file() or path.suffix.lower() not in {".c", ".h", ".java", ".py", ".inc"}:
                continue
            if "build" in path.parts or "__pycache__" in path.parts:
                continue
            digest.update(str(path.relative_to(ROOT)).encode())
            digest.update(_sha256_file(path))
    return digest.hexdigest()


_CACHE = None


def _cached_report():
    global _CACHE
    if _CACHE is not None:
        return _CACHE
    cache = ROOT / "build/reach-prune/common.json"
    digest = _input_digest()
    if cache.is_file():
        loaded = json.loads(cache.read_text(encoding="utf-8"))
        if loaded.get("input_sha256") == digest:
            _CACHE = loaded
            return loaded
    report = analyze_common()
    report["input_sha256"] = digest
    cache.parent.mkdir(parents=True, exist_ok=True)
    cache.write_text(json.dumps(report), encoding="utf-8")
    _CACHE = report
    return report


def prove_declared_jump_slots(module="msvcr71"):
    """Declared switch slots are HIGHLOW relocs whose dwords point into the image.

    classify_reloc ignores those sites, so a slot cannot by itself root the
    alias it names. A target may still be live because some other edge reaches it.
    """
    filename, declared = _module_filename(module)
    catalog = _load_catalog(_catalog("toe", module))
    sorted_entries = sorted(catalog)
    ends = [catalog[item]["end"] for item in sorted_entries]
    entry_set = set(sorted_entries)
    slots = _jump_slots(module, declared)
    if not slots:
        raise RuntimeError(module + " has no declared jump slots")
    image_path = _image("toe", filename)
    _roots, _edges, _taken, _names, _imports, image_base, reloc_rvas, export_vas = _pe_facts(
        image_path, entry_set, ends, sorted_entries, slots)
    if image_base != declared:
        raise RuntimeError("image base mismatch")
    missing = slots - reloc_rvas
    if missing:
        raise RuntimeError("%d declared jump-slot RVAs are not HIGHLOW relocs" % len(missing))
    pe = pefile.PE(data=image_path.read_bytes(), fast_load=True)
    mapped = pe.get_memory_mapped_image()
    limit = image_base + pe.OPTIONAL_HEADER.SizeOfImage
    outside = []
    for rva in slots:
        value = _read_u32(mapped, rva)
        kind, _target, _owners = classify_reloc(
            rva, value, image_base, slots, entry_set, sorted_entries, ends)
        if kind != "ignore" or value is None or not (image_base <= value < limit):
            outside.append(rva)
    pe.close()
    if outside:
        raise RuntimeError("declared jump slots are not intra-image pointers: %d" % len(outside))
    return {"module": module, "slots": len(slots), "exports": len(export_vas)}


def main():
    import sys
    proof = prove_declared_jump_slots()
    print("jump-slots", proof, flush=True)
    report = _cached_report()
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else None
    for row in report["modules"]:
        line = "%s functions=%d live=%d static_dead=%d vetoed=%d dead=%d kinds=%s x86_sum=%d taken=%d open=%d eh=%d problems=%s" % (
            row["module"], row["functions"], row["live"], row["static_dead"], row["profile_vetoed"],
            row["dead"], row["dead_by_kind"], row["dead_x86_bytes_sum"], row["address_taken"],
            row["open_indirect"], row["eh_roots"], row["problems"])
        print(line, flush=True)
    print("dead_total", report["dead"], report.get("profile_veto"), flush=True)
    if out is not None:
        out.parent.mkdir(parents=True, exist_ok=True)
        stored = dict(report)
        stored["jump_slot_proof"] = proof
        out.write_text(json.dumps(stored), encoding="utf-8")
        print("wrote", out, flush=True)
    failed = [row["module"] for row in report["modules"] if row["problems"]]
    if failed:
        raise SystemExit("reachability proof failed: " + ",".join(failed))


if __name__ == "__main__":
    main()
