"""The native renderers (android/render) in the Heroes V 1.6 and Hammers of Fate 2.1 engines (TECHDEBT-LEGACY
T20/T22): their APK engines compile the renderer instead of the Direct3D 9 layer, as Tribes of the East's.

The renderer code names Tribes of the East's guest addresses. Each legacy contract maps every one it uses
(config/<edition>.patches.json: `reference_addresses` per file, `addresses`), and
tools/port_patches.adapt_host_source rewrites the engine's copies. With the three pinned exes at hand
(generated[/<edition>]/input/H5_Game.exe, the player's private files) the functions behind those addresses and
the code the renderer's behaviour rests on are compared instruction by instruction: a walk of every branch from
the entry, relocated dwords and call targets as wildcards, struct offsets and immediates exact. They are
identical, or differ exactly by the instructions recorded in FUNCTIONS.
"""
import difflib
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from editions import EDITION_IDS, edition_spec, generated_root, module_manifest  # noqa: E402
from port_patches import adapt_host_source, legacy_ui_branch, load_contract, native_overrides  # noqa: E402

RENDER = ROOT / "android/render"
LEGACY = ("vanilla", "hof")
TOKEN = re.compile(rb"(?:0x|sub_)([0-9A-Fa-f]{8})(?![0-9A-Fa-f])")
COMMENT = re.compile(rb"/\*.*?\*/|//[^\n]*", re.S)
EXE_RANGE = (0x00400000, 0x02000000)      # the exes' code and data (all three load at 0x00400000)
# What the renderer's code names (a new address needs its legacy mapping and a row in FUNCTIONS first).
USED = {
    "android/render/h5r_device.c": {"00A3FB70"},                                   # H5's frame (BeginScene pump)
    "android/render/h5r_host.c": {"00A46BC0", "00C308B0", "00E6F67C", "01022BB8"},  # UI quads, benchmark, fonts
    "android/render/h5r_pool.c": {"00C3A3C0", "00C3A430"},                          # user-geometry pool hooks
}
# Tribes of the East's function -> (1.6, 2.1, {edition: the instructions 3.1 has more}); None: identical.
FUNCTIONS = {
    "00A46BC0": ("00A9F7F0", "00A43420", None),   # C2DQuadsRenderer flush: the UI-quad wrapper (NATIVE_OVERRIDES)
    "00A46E70": ("00A9FAA0", "00A436D0", None),   # C2DQuadsRenderer setup (flushes, then the blend mode at +4)
    "00A47260": ("00A9FE90", "00A43AC0", None),   # an interface quad (the transition's layers)
    "00C308B0": ("00B21310", "00AC6A70", None),   # the graphics benchmark's GPU wait (NATIVE_OVERRIDES)
    "00A3FB70": ("007D7F30", "00448B80", {"vanilla": ["call F"], "hof": ["call F"]}),  # H5's frame: 3.1 calls 0x00C31DD0
    "00A3F980": ("007D7D40", "00448990", None),   # the FSAA option's multisample quality
    "00A410C0": ("007D92C0", "00449E20", None),   # Direct3DCreate9, CreateDevice and its parameters
    "00C73100": ("00A5CC70", "00B6D5E0", None),   # the thumbnail: the exes' only D3DX calls
    "00C3A3C0": ("00B2ADA0", "00AD0540", None),   # pool allocation Lock (slot 4)
    "00C3A430": ("00B2AE10", "00AD05B0", None),   # pool allocation Unlock (slot 5)
    "00C3A3E0": ("00B2ADC0", "00AD0560", {"vanilla": ["test eax, eax", "jne L"]}),  # physical map: 1.6 ignores Lock's result
    "00C329D0": ("00B23120", "00AC87A0", None),   # physical unmap before a draw
    "00C3A2E0": ("00B2ACC0", "00AD0460", None),   # allocation constructors (vtable E8BF40) ...
    "00C3A500": ("00B2AEE0", "00AD0680", None),   # ... (vtable E8BFA0)
    "00C3A460": ("00B2AE40", "00AD05E0", None),
    "00C3A660": ("00B2B040", "00AD07E0", None),   # the allocator
    "00C3A7D0": ("00B2B1B0", "00AD0950", None),
    "00C3A880": ("00B2B260", "00AD0A00", None),
    "00CB31E0": ("00AD86E0", "00B8E700", {"vanilla": ["mov dword ptr [esp + 0x24], ebx"],
                                          "hof": ["mov dword ptr [esp + 0x24], ebx"]}),  # battle transition (see below)
    "00CB3130": ("00AD8630", "00B8E650", None),   # its 256x256 targets
    "00CB2E10": ("00AD8310", "00B8E330", None),   # its two layer draws of ten quads
    "00CB2FB0": ("00AD84B0", "00B8E4D0", None),
    "00C2FF20": ("00B209D0", "00AC6130", None),   # its StretchRect capture
    "00474830": ("00AC6AD0", "009AD280", None),   # CTextLocaleInfo registered under key 0x2016EB40
    "00A4AA50": ("009CD400", "009B5270", None),   # the registry lookup (0x01022BB8)
    "00A54530": ("00ABBD20", "00B5FC90", None),   # CTextLocaleInfo constructor (vtable 0x00E6F67C)
    "008800B0": ("008C7930", "008613A0", None),   # the radix pass (android/host/radix_native.c, T22)
}
# The pool allocations' interface vtables: six slots, Lock at 4, Unlock at 5.
POOL_VTABLES = {"00E8BF40": ("00E550C4", "00E27684"), "00E8BFA0": ("00E55124", "00E276E4")}
# The radix kernel's guest addresses: the pass, its two allocator calls and their call sites.
RADIX = {"008800B0", "008791F0", "00879240", "008800EC", "008801E8"}


def active_code(path):
    """A legacy engine's view of a source: its edition branch, comments removed."""
    return COMMENT.sub(b" ", legacy_ui_branch(Path(path).read_bytes().replace(b"\r\n", b"\n"), True))


def guest_addresses(text):
    return {m[1].decode().upper() for m in TOKEN.finditer(text) if EXE_RANGE[0] <= int(m[1], 16) < EXE_RANGE[1]}


class RendererAddressMapTest(unittest.TestCase):
    def test_every_guest_address_of_the_renderer_is_mapped_for_both_legacy_engines(self):
        found = {}
        for path in sorted(RENDER.glob("*.[ch]")):
            used = guest_addresses(active_code(path))
            if used:
                found[path.relative_to(ROOT).as_posix()] = used
        self.assertEqual(found, USED)
        for edition in LEGACY:
            contract = load_contract(edition)
            for relative, used in USED.items():
                with self.subTest(edition=edition, file=relative):
                    self.assertEqual(set(contract["reference_addresses"].get(relative, ())), used)
                    for address in used:
                        self.assertRegex(contract["addresses"].get(address, ""), r"^[0-9A-F]{8}$", address)
                    if relative.endswith(".c"):
                        self.assertIn(relative, contract["sources"])          # pinned with its mapping

    def test_the_mapped_addresses_are_the_compared_functions(self):
        for edition, column in zip(LEGACY, (0, 1)):
            addresses = load_contract(edition)["addresses"]
            for address in set().union(*USED.values()) - {"00E6F67C", "01022BB8"}:
                with self.subTest(edition=edition, address=address):
                    self.assertEqual(addresses[address], FUNCTIONS[address][column])

    def test_adapted_renderer_names_each_engines_addresses(self):
        for edition in LEGACY:
            addresses = load_contract(edition)["addresses"]
            with self.subTest(edition=edition), tempfile.TemporaryDirectory() as out:
                for relative in sorted(USED):
                    adapted, flags = adapt_host_source(ROOT / relative, Path(out), edition)
                    self.assertEqual(flags, ["-I" + str(RENDER)])
                    code = COMMENT.sub(b" ", adapted.read_bytes())
                    self.assertFalse(guest_addresses(code) & USED[relative], relative)
                    self.assertEqual(guest_addresses(code), {addresses[a] for a in USED[relative]}, relative)
                host = adapted.with_name("h5r_host.c").read_text(encoding="utf-8")
                quads, wait = (native_overrides(edition, (name,))[0] for name in ("sub_00A46BC0", "sub_00C308B0"))
                self.assertIn("void %s_lifted(void);\nvoid %s(void)\n{" % (quads, quads), host)
                self.assertIn("void %s(void)\n{\n    h5r_finish();" % wait, host)
                device = adapted.with_name("h5r_device.c").read_text(encoding="utf-8")
                self.assertIn("if (g_cur_func == 0x%su && !d->in_scene" % addresses["00A3FB70"], device)
                pool = adapted.with_name("h5r_pool.c").read_text(encoding="utf-8")
                self.assertIn("enum { POOL_LOCK_VA = 0x%su, POOL_UNLOCK_VA = 0x%su };"
                              % (addresses["00C3A3C0"], addresses["00C3A430"]), pool)
                library, _ = adapt_host_source(RENDER / "h5r_shaderlib.c", Path(out), edition)
                self.assertIn('#define LIB_FILE "h5r_shaderlib-" HOMM5_EDITION ".bin"\n',
                              library.read_text(encoding="utf-8"))
        for relative in USED:
            self.assertEqual(adapt_host_source(ROOT / relative, ROOT / "build/unused", "toe"), (ROOT / relative, []))
        toe = (RENDER / "h5r_shaderlib.c").read_text(encoding="utf-8")
        self.assertIn('#else\n#define LIB_FILE "h5r_shaderlib.bin"\n#endif', toe.replace("\r\n", "\n"))

    def test_radix_kernel_names_each_engines_pass(self):
        # radix_native.c is the production body of 0x008800B0 with a fast path (tests/test_radix_native.py runs
        # each engine's copy against its own production body); its call sites sit at the same offsets.
        source = "android/host/radix_native.c"
        self.assertEqual(guest_addresses(active_code(ROOT / source)), RADIX)
        import native_routes
        entries, router, algorithm, _ = native_routes.LATE_ROUTES["radix_pass"]
        for edition in LEGACY:
            contract = load_contract(edition)
            addresses = contract["addresses"]
            with self.subTest(edition=edition):
                self.assertEqual(set(contract["reference_addresses"][source]), RADIX)
                self.assertIn(source, contract["sources"])
                self.assertIn(source, contract["features"]["native_algorithms"])
                base = int(addresses["008800B0"], 16)
                self.assertEqual(addresses["008800B0"], FUNCTIONS["008800B0"][LEGACY.index(edition)])
                self.assertEqual(entries[edition], addresses["008800B0"])
                for site in ("008800EC", "008801E8"):
                    self.assertEqual(int(addresses[site], 16) - base, int(site, 16) - 0x008800B0)
                with tempfile.TemporaryDirectory() as out:
                    adapted, _ = adapt_host_source(ROOT / source, Path(out), edition)
                    text = adapted.read_text(encoding="utf-8")
                self.assertIn("void void_radix_pass_dispatch(void) { if (radix_original()) sub_%s(); else radix_pass(); }"
                              % addresses["008800B0"], text)
                self.assertIn("RECOMP_CALL_P(sub_%s, 0x17u, 0x17u, 0, 0x%su);" % (addresses["008791F0"], addresses["008800EC"]),
                              text)
                self.assertIn("RECOMP_CALL_P(sub_%s, 0x17u, 0x17u, 0, 0x%su);" % (addresses["00879240"], addresses["008801E8"]),
                              text)

    def test_the_frame_pump_address_is_the_legacy_frame_marker(self):
        # The legacy engines mark their frame's BeginScene call in a generated patch (ToE: build_android.py).
        for edition in LEGACY:
            contract = load_contract(edition)
            frame = contract["addresses"]["00A3FB70"]
            marks = [p for p in contract["generated_patches"] if p["function"] == "sub_" + frame]
            with self.subTest(edition=edition):
                self.assertEqual(len(marks), 1)
                self.assertIn("call dword ptr [edx + 0xa4]", marks[0]["old"])
                self.assertTrue(marks[0]["new"].startswith("    g_cur_func = 0x%su; RECOMP_ICALL(MEM32(edx + 0xA4)); "
                                                           "g_cur_func = 0;" % frame))


class LegacyEngineBuildTest(unittest.TestCase):
    def test_every_apk_engine_has_only_the_native_renderers(self):
        import build_android
        try:
            for edition in EDITION_IDS:
                build_android.configure_edition(edition)
                with self.subTest(edition=edition):
                    render = build_android.render_sources(True)
                    self.assertEqual(render, sorted(path for path in RENDER.glob("*.c")
                                                    if path.name != "h5r_translate.c"))
                    names = {path.name for path in build_android.host_sources(True)}
                    self.assertFalse(names & set(build_android.OLD_RENDERER))
                    self.assertTrue(set(build_android.OLD_RENDERER) <= {p.name for p in build_android.host_sources(False)})
                    self.assertEqual(build_android.render_sources(False), [])
        finally:
            build_android.configure_edition("toe")

    def test_shader_libraries_are_per_edition(self):
        import build_game_apk
        import build_shaderlib
        library = (RENDER / "h5r_shaderlib.c").read_text(encoding="utf-8")
        self.assertIn('Assets.shaders(this, gameEdition())',
                      (ROOT / "android/app/src/org/homm5/port/GameActivity.java").read_text(encoding="utf-8"))
        assets = (ROOT / "android/app/src/org/homm5/port/Assets.java").read_text(encoding="utf-8")
        self.assertIn('String name = "shaders" + Games.suffix(edition);', assets)
        for edition in EDITION_IDS:
            with self.subTest(edition=edition):
                name = "h5r_shaderlib.bin" if edition == "toe" else "h5r_shaderlib-" + edition + ".bin"
                self.assertEqual(build_shaderlib.library_name(edition), name)
                self.assertEqual(build_game_apk.shader_library_name(edition), name)
                self.assertEqual(build_game_apk.shader_library(edition),
                                 generated_root(edition) / "shaders" / name)
                build_shaderlib.configure(edition)
                exe = next(row for row in module_manifest(edition) if row.get("exe"))
                self.assertEqual(build_shaderlib.EXE, generated_root(edition) / "input" / exe["file"])
                self.assertEqual(build_shaderlib.pinned_exe_sha(), exe["sha256"])
                self.assertEqual(build_shaderlib.OUT_DIR / build_shaderlib.LIBRARY, build_game_apk.shader_library(edition))
                self.assertEqual(build_shaderlib.VARIANTS, ROOT / "config" / (edition + ".shader-variants.json"))
        build_shaderlib.configure("toe")
        self.assertEqual((build_shaderlib.EXE, build_shaderlib.OUT_DIR, build_shaderlib.WORK),
                         (ROOT / "generated/input/H5_Game.exe", ROOT / "generated/shaders", ROOT / "build/shaderlib"))
        self.assertEqual(build_shaderlib.TOOL_DIR, ROOT / "build/shaderlib/host")
        self.assertIn('#define LIB_FILE "h5r_shaderlib-" HOMM5_EDITION ".bin"', library)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "config").mkdir()
            (root / "config/editions.json").write_bytes((ROOT / "config/editions.json").read_bytes())
            for edition in EDITION_IDS:
                path = generated_root(edition, root) / "shaders" / build_game_apk.shader_library_name(edition)
                path.parent.mkdir(parents=True)
                path.write_bytes(edition.encode())
            engine = root / "engine.so"
            engine.write_bytes(b"\0loader " + b"h5r_shaderlib-vanilla.bin" + b"\0")
            (root / "assets").mkdir()          # stage_assets made it
            saved = build_game_apk.ROOT
            build_game_apk.ROOT = root
            try:
                self.assertTrue(build_game_apk.needs_shaders(engine, "vanilla"))
                self.assertFalse(build_game_apk.needs_shaders(engine, "toe"))
                self.assertFalse(build_game_apk.needs_shaders(engine, "hof"))
                build_game_apk.stage_shaders(root / "assets", EDITION_IDS)
            finally:
                build_game_apk.ROOT = saved
            for edition in EDITION_IDS:
                folder = root / "assets" / ("shaders" + edition_spec(edition)["assets_suffix"])
                name = build_game_apk.shader_library_name(edition)
                self.assertEqual(sorted(p.name for p in folder.iterdir()), sorted(["index.txt", name]))
                self.assertEqual((folder / name).read_bytes(), edition.encode())
                self.assertEqual((folder / "index.txt").read_text(encoding="utf-8"),
                                 f"{name} {len(edition)} {hashlib.sha256(edition.encode()).hexdigest()}\n")

    def test_every_launcher_card_offers_the_native_renderers(self):
        spec = json.loads((ROOT / "android/port.json").read_text(encoding="utf-8"))
        renderers = ["gles", "vulkan", "vulkan-turnip", "vulkan-panvk"]
        self.assertEqual({d["id"]: d["renderers"] for d in spec["distributions"]},
                         {edition: renderers for edition in EDITION_IDS})
        modes = {m["id"]: m for m in spec["renderers"]["modes"]}
        for mode in renderers:
            self.assertNotIn("Tribes of the East", modes[mode]["description"]["en"])


def exes_available():
    for edition in EDITION_IDS:
        exe = next(row for row in module_manifest(edition) if row.get("exe"))
        path = generated_root(edition) / "input" / exe["file"]
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != exe["sha256"]:
            return False
    return True


_images = {}


def image(edition):
    """(base, relocated dword VAs, memory image, executable ranges) of an edition's pinned exe."""
    if edition not in _images:
        import pefile
        exe = next(row for row in module_manifest(edition) if row.get("exe"))
        pe = pefile.PE(str(generated_root(edition) / "input" / exe["file"]), fast_load=True)
        pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_BASERELOC"]])
        base = pe.OPTIONAL_HEADER.ImageBase
        relocs = {base + entry.rva for block in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", [])
                  for entry in block.entries if entry.type == 3}
        code = [(base + s.VirtualAddress, base + s.VirtualAddress + s.Misc_VirtualSize)
                for s in pe.sections if s.Characteristics & 0x20000000]
        _images[edition] = (base, relocs, pe.get_memory_mapped_image(), code)
    return _images[edition]


def walk(edition, entry):
    """Every instruction reached from entry through direct branches (a jmp away is a tail call)."""
    import capstone
    base, _, memory, _ = image(edition)
    decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    seen, pending = {}, [entry]
    while pending:
        va = pending.pop()
        while va not in seen:
            insn = next(decoder.disasm(bytes(memory[va - base:va - base + 16]), va, 1))
            seen[va] = insn
            target = int(insn.op_str, 16) if re.fullmatch(r"0x[0-9a-f]+", insn.op_str) else None
            if insn.mnemonic.startswith("ret") or insn.mnemonic == "int3":
                break
            if insn.mnemonic == "jmp":
                if target is None or not entry <= target < entry + 0x1000:
                    break
                va = target
                continue
            if target is not None and insn.mnemonic != "call" and insn.mnemonic[0] in "jl":
                pending.append(target)
            va += insn.size
    return seen


def normalised(edition, entry, labels=True):
    """The walk in address order: relocated dwords R, branches inside the function L<n>, calls F; with the
    relocated values and call targets in order."""
    base, relocs, memory, _ = image(edition)
    seen = walk(edition, entry)
    index = {va: k for k, va in enumerate(sorted(seen))}
    rows, data, calls = [], [], []
    for va in sorted(seen):
        insn = seen[va]
        text = f"{insn.mnemonic} {insn.op_str}".strip()
        for at in range(va, va + insn.size):
            if at in relocs:
                value = struct.unpack_from("<I", memory, at - base)[0]
                text = re.sub(rf"0x0*{value:x}\b", "R", text)
                data.append(value)
        if insn.mnemonic[0] in "jlc" and re.fullmatch(r"0x[0-9a-f]+", insn.op_str):
            target = int(insn.op_str, 16)
            if target in seen:
                text = f"{insn.mnemonic} L{index[target]}" if labels else f"{insn.mnemonic} L"
            elif insn.mnemonic == "call" or insn.mnemonic == "jmp" or insn.mnemonic[0] == "j":
                text = f"{insn.mnemonic} F"
                calls.append(target)
        rows.append(text)
    return rows, data, calls


@unittest.skipUnless(exes_available(), "the three pinned H5_Game.exe images (generated/*/input) are private inputs")
class LegacyMachineCodeTest(unittest.TestCase):
    def test_functions_match_or_differ_as_recorded(self):
        for toe, row in FUNCTIONS.items():
            for edition, legacy in zip(LEGACY, row[:2]):
                with self.subTest(function=toe, edition=edition):
                    extra = (row[2] or {}).get(edition)
                    a, a_data, a_calls = normalised("toe", int(toe, 16), labels=not extra)
                    b, b_data, b_calls = normalised(edition, int(legacy, 16), labels=not extra)
                    if not extra:
                        self.assertEqual(a, b)
                        self.assertEqual(len(a_data), len(b_data))
                        self.assertEqual(len(a_calls), len(b_calls))
                        continue
                    removed = []
                    for tag, i1, i2, j1, j2 in difflib.SequenceMatcher(a=a, b=b, autojunk=False).get_opcodes():
                        self.assertIn(tag, ("equal", "delete"), (tag, a[i1:i2], b[j1:j2]))
                        if tag == "delete":
                            removed += a[i1:i2]
                    self.assertEqual(removed, extra)

    def pairs(self, toe, edition):
        legacy = FUNCTIONS[toe][LEGACY.index(edition)]
        _, a, a_calls = normalised("toe", int(toe, 16))
        _, b, b_calls = normalised(edition, int(legacy, 16))
        return dict(zip(a, b)), dict(zip(a_calls, b_calls))

    def test_data_the_renderer_reads_maps_to_the_contracts_addresses(self):
        for edition in LEGACY:
            addresses = {int(k, 16): int(v, 16) for k, v in load_contract(edition)["addresses"].items()}
            with self.subTest(edition=edition):
                registry, _ = self.pairs("00A4AA50", edition)
                self.assertEqual(registry[0x01022BB8], addresses[0x01022BB8])
                locale, _ = self.pairs("00A54530", edition)
                self.assertEqual(locale[0x00E6F67C], addresses[0x00E6F67C])
                _, calls = self.pairs("00A46E70", edition)
                self.assertEqual(calls[0x00A46BC0], addresses[0x00A46BC0])
                _, calls = self.pairs("00C3A3C0", edition)
                self.assertEqual(calls[0x00C3A3E0], int(FUNCTIONS["00C3A3E0"][LEGACY.index(edition)], 16))
                for toe_vt, constructor in (("00E8BF40", "00C3A2E0"), ("00E8BFA0", "00C3A500")):
                    data, _ = self.pairs(constructor, edition)
                    self.assertEqual(data[int(toe_vt, 16)], int(POOL_VTABLES[toe_vt][LEGACY.index(edition)], 16))
                _, calls = self.pairs("008800B0", edition)
                self.assertEqual(calls, {0x008791F0: addresses[0x008791F0], 0x00879240: addresses[0x00879240]})
        # The key CTextLocaleInfo is registered and looked up under is an immediate: the same in all three.
        for edition, va in (("toe", "00474830"), *zip(LEGACY, FUNCTIONS["00474830"][:2])):
            rows, _, _ = normalised(edition, int(va, 16))
            self.assertEqual(rows.count("mov ecx, 0x2016eb40") + rows.count("mov edx, 0x2016eb40"), 3, edition)

    def test_pool_hooks_see_every_lock_and_unlock(self):
        # The dispatch hooks (h5r_pool.c) see a call only when it goes through the vtables.
        for edition, column in (("toe", None), ("vanilla", 0), ("hof", 1)):
            base, relocs, memory, code = image(edition)
            lock = 0x00C3A3C0 if column is None else int(FUNCTIONS["00C3A3C0"][column], 16)
            unlock = 0x00C3A430 if column is None else int(FUNCTIONS["00C3A430"][column], 16)
            vtables = [int(t if column is None else row[column], 16) for t, row in POOL_VTABLES.items()]
            with self.subTest(edition=edition):
                for vtable, toe_vtable in zip(vtables, POOL_VTABLES):
                    slots = [struct.unpack_from("<I", memory, vtable + 4 * i - base)[0] for i in range(6)]
                    self.assertTrue(all(vtable + 4 * i in relocs for i in range(6)))
                    self.assertEqual(slots[4:6], [lock, unlock])
                    if column is not None:
                        toe_base, _, toe_memory, _ = image("toe")
                        toe_slots = [struct.unpack_from("<I", toe_memory, int(toe_vtable, 16) + 4 * i - toe_base)[0]
                                     for i in range(6)]
                        for toe_fn, fn in zip(toe_slots, slots):
                            self.assertEqual(normalised("toe", toe_fn)[0], normalised(edition, fn)[0], hex(toe_fn))
                for target in (lock, unlock):
                    refs = sorted(at for at in relocs if struct.unpack_from("<I", memory, at - base)[0] == target)
                    self.assertEqual(refs, sorted(vt + (16 if target == lock else 20) for vt in vtables))
                direct = []
                for lo, hi in code:
                    chunk = bytes(memory[lo - base:hi - base])
                    for match in re.finditer(rb"[\xE8\xE9]", chunk):
                        at = match.start()
                        if at + 5 <= len(chunk) and \
                                (lo + at + 5 + struct.unpack_from("<i", chunk, at + 1)[0]) & 0xFFFFFFFF in (lock, unlock):
                            direct.append(hex(lo + at))
                self.assertEqual(direct, [])


if __name__ == "__main__":
    unittest.main()
