"""Legacy editions use the same FMOD 3.75 native output as Tribes of the East.

The unpacked fmod.dll images are compared at the hooked guest addresses, and each
game EXE is checked for FSOUND_SetOutput(2) plus the video player's DirectSound
buffer contract. A mismatch must keep DirectSound; this test fails closed if an
image or a required byte is missing.
"""
from pathlib import Path
import struct
import unittest

import pefile

ROOT = Path(__file__).resolve().parents[1]
GENERATED = ROOT / "generated"

FMOD = {
    "toe": GENERATED / "input" / "fmod.dll",
    "vanilla": GENERATED / "vanilla" / "input" / "fmod.dll",
    "hof": GENERATED / "hof" / "input" / "fmod.dll",
}
GAME = {
    "toe": GENERATED / "input" / "H5_Game.exe",
    "vanilla": GENERATED / "vanilla" / "input" / "H5_Game.exe",
    "hof": GENERATED / "hof" / "input" / "H5_Game.exe",
}

# Hooked inside fmod.dll (image base 0x11000000). Same in every edition.
SET_OUTPUT = 0x11021DEA
MIXER_THREAD = 0x11012A68
MIX_BLOCK = 0x110129F2
STATE_POINTER = 0x110472D0
DSOUND_DRIVER = 0x110421B0
NOSOUND_DRIVER = 0x11042390
GET_OUTPUT_HANDLE = 0x110229B3

DSOUND_ENTRIES = (
    0x1100C9F7, 0x1100CBFE, 0x1100CEF0, 0x1100CF96, 0x1100CFC3, 0x1100CAE4, 0x1100CBF8, 0x1100E245,
    0x1100DAE6, 0x1100E292, 0x1100E2E3, 0x1100E2FF, 0x1100F256, 0x1100F27A, 0x1100F302, 0x1100F42F,
    0x1100F49A, 0x1100F4EC, 0x1100F528,
)
NOSOUND_ENTRIES = (
    0x1100F55B, 0x1100F589, 0x1100F585, 0x1100F5B9, 0x1100F5ED, 0x1100F585, 0x1100F586, 0x1100F585,
    0x1100F73E, 0x1100F720, 0x1100F7AD, 0x1100F7EE, 0x1100F82F, 0x1100F859, 0x1100F859, 0x1100F720,
    0x1100F71C, 0x1100F866, 0x1100F720,
)

# call rel32 of _FSOUND_SetOutput@4. First argument is 2 (DSOUND); the second is -1.
SET_OUTPUT_CALLS = {
    "toe": ((0x00D02153, 2), (0x00D021BE, -1)),
    "vanilla": ((0x007E6CA3, 2), (0x007E6D0E, -1)),
    "hof": ((0x00AAC123, 2), (0x00AAC18E, -1)),
}
# mov dword [esi+0x514], 0x180  then later call dword [ecx+0xC] (CreateSoundBuffer)
# and the IDirectSound8 QueryInterface push of the IID.
VIDEO = {
    "toe": {"flags": 0x0049C417, "create": 0x0049C46A, "qi": 0x0049C351},
    "vanilla": {"flags": 0x00BDFC57, "create": 0x00BDFCAA, "qi": 0x00BDFB91},
    "hof": {"flags": 0x00A02A47, "create": 0x00A02A9A, "qi": 0x00A02981},
}
IID_DS8 = bytes([0x93, 0x7E, 0x0A, 0xC5, 0x95, 0xF3, 0x34, 0x48,
                 0x9E, 0xF6, 0x7F, 0xA9, 0x9D, 0xE5, 0x09, 0x66])


def load(path):
    if not path.is_file():
        raise AssertionError(f"missing image {path}")
    pe = pefile.PE(str(path), fast_load=True)
    return pe, path.read_bytes()


def at_va(pe, data, va, size):
    off = pe.get_offset_from_rva(va - pe.OPTIONAL_HEADER.ImageBase)
    blob = data[off:off + size]
    if len(blob) != size:
        raise AssertionError(f"short read at {va:#x}")
    return blob


def dwords(pe, data, va, count):
    return struct.unpack("<" + "I" * count, at_va(pe, data, va, 4 * count))


class LegacyAudioAddressTest(unittest.TestCase):
    def test_fmod_images_share_the_hooked_layout(self):
        images = {name: load(path) for name, path in FMOD.items()}
        toe_pe, toe = images["toe"]
        for name, (pe, data) in images.items():
            self.assertEqual(pe.OPTIONAL_HEADER.ImageBase, 0x11000000, name)
            for section in (b".text", b".rdata", b".data"):
                a = next(s for s in toe_pe.sections if s.Name.startswith(section))
                b = next(s for s in pe.sections if s.Name.startswith(section))
                self.assertEqual(a.Misc_VirtualSize, b.Misc_VirtualSize, (name, section))
                self.assertEqual(
                    toe[a.PointerToRawData:a.PointerToRawData + a.SizeOfRawData],
                    data[b.PointerToRawData:b.PointerToRawData + b.SizeOfRawData],
                    (name, section))
            pe.parse_data_directories(directories=[
                pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"]])
            exports = {sym.name: pe.OPTIONAL_HEADER.ImageBase + sym.address
                       for sym in pe.DIRECTORY_ENTRY_EXPORT.symbols if sym.name}
            self.assertEqual(exports[b"_FSOUND_SetOutput@4"], SET_OUTPUT, name)
            self.assertEqual(exports[b"_FSOUND_GetOutputHandle@0"], GET_OUTPUT_HANDLE, name)
            # SetOutput prologue: call FSOUND_Init's helper, then read the state pointer.
            self.assertEqual(at_va(pe, data, SET_OUTPUT, 11),
                             bytes.fromhex("e8ab05ffff8b0dd0720411"), name)
            self.assertEqual(at_va(pe, data, MIXER_THREAD, 8),
                             bytes.fromhex("a1d072041156578b"), name)
            self.assertEqual(at_va(pe, data, MIX_BLOCK, 6),
                             bytes.fromhex("a1d07204118b"), name)
            # off_110472D0 holds the FSOUND state (the "FSOUND Primary" string follows the pointer).
            self.assertEqual(at_va(pe, data, STATE_POINTER, 4), bytes.fromhex("a07a0411"), name)
            self.assertEqual(dwords(pe, data, DSOUND_DRIVER, 22)[:3], (0, 0, 1), name)
            self.assertEqual(dwords(pe, data, DSOUND_DRIVER, 22)[3:], DSOUND_ENTRIES, name)
            self.assertEqual(dwords(pe, data, NOSOUND_DRIVER, 22)[3:], NOSOUND_ENTRIES, name)

    def test_each_game_calls_set_output_2_and_the_same_video_buffer(self):
        for name, path in GAME.items():
            pe, data = load(path)
            pe.parse_data_directories(directories=[
                pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]])
            fmod = next(e for e in pe.DIRECTORY_ENTRY_IMPORT if e.dll.lower() == b"fmod.dll")
            imported = {imp.name for imp in fmod.imports if imp.name}
            self.assertIn(b"_FSOUND_SetOutput@4", imported, name)
            self.assertIn(b"_FSOUND_GetOutputHandle@0", imported, name)
            set_output_slot = next(imp.address for imp in fmod.imports if imp.name == b"_FSOUND_SetOutput@4")
            self.assertFalse(any(e.dll.lower() == b"dsound.dll"
                                 for e in pe.DIRECTORY_ENTRY_IMPORT), name)
            for va, argument in SET_OUTPUT_CALLS[name]:
                immediate = argument & 0xFF
                self.assertEqual(at_va(pe, data, va - 2, 2), bytes((0x6A, immediate)), (name, hex(va)))
                self.assertEqual(at_va(pe, data, va, 1), b"\xe8", (name, hex(va)))
                target = va + 5 + struct.unpack("<i", at_va(pe, data, va + 1, 4))[0]
                self.assertEqual(at_va(pe, data, target, 6), b"\xff\x25" + struct.pack("<I", set_output_slot),
                                 (name, hex(va)))
            video = VIDEO[name]
            # mov dword ptr [esi+0x514], 0x180
            self.assertEqual(at_va(pe, data, video["flags"], 10),
                             bytes.fromhex("c7861405000080010000"), name)
            # call dword ptr [ecx+0xC]
            self.assertEqual(at_va(pe, data, video["create"], 3), b"\xff\x51\x0c", name)
            # push imm32 of the IDirectSound8 IID, and the IID bytes are in the image
            iid_va = struct.unpack("<I", at_va(pe, data, video["qi"], 4))[0]
            self.assertEqual(at_va(pe, data, video["qi"] - 1, 1), b"\x68", name)
            self.assertEqual(at_va(pe, data, iid_va, 16), IID_DS8, name)

if __name__ == "__main__":
    unittest.main()
