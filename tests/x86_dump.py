"""The original x86 code of an edition on the guest memory recorded in a battle (Unicorn), for tests that compare a native replacement or a
changed body with the game itself. Pages come from the recording on first use; it is private and read only, None without one."""
import struct

import numpy as np

from test_static_tls import ROOT

RUNS = ROOT / 'build/relay-gen129/prof18/runs'
IMAGES = (0x400000, 0x10000000, 0x11000000, 0x12000000, 0x13000000, 0x14000000, 0x50000000)
IMPORTS, STACK, STOP, HEAP, HEAP_BYTES = 0x7FF00000, 0x7F000000, 0x7E000000, 0x90000000, 0x20000000
# Win32 functions the game's allocator and counted objects use; any other import ends the run.
ARGUMENTS = {'HeapAlloc': 3, 'HeapFree': 3, 'HeapSize': 3, 'VirtualAlloc': 4, 'VirtualFree': 3, 'EnterCriticalSection': 1, 'LeaveCriticalSection': 1,
             'InterlockedIncrement': 1, 'InterlockedDecrement': 1, 'InterlockedExchange': 2, 'GetCurrentThreadId': 0, 'GetLastError': 0, 'SetLastError': 1,
             'Sleep': 1, 'GetTickCount': 0}


def recording(edition):
    found = sorted((RUNS / f'{edition}-battle').glob('attempt-*/battle.mem'), key=lambda p: p.stat().st_mtime)
    return found[-1] if found else None


class Recording:
    """(kind, address, size, protection) records: 1 a region, 2 its bytes, 0 the end."""

    def __init__(self, path):
        data, at, self.parts = np.memmap(path, dtype=np.uint8, mode='r'), 0, []
        while True:
            kind, va, size, _ = struct.unpack('<4I', data[at:at + 16].tobytes())
            at += 16
            if not kind:
                break
            if kind != 1:
                self.parts.append((va, data[at:at + size]))
                at += size
        self.starts = np.array([va for va, _ in self.parts], np.int64)

    def read(self, va, size):
        out, i = np.zeros(size, np.uint8), max(0, int(np.searchsorted(self.starts, va, 'right')) - 1)
        while i < len(self.parts) and self.parts[i][0] < va + size:
            start, data = self.parts[i]
            a, b = max(va, start), min(va + size, start + len(data))
            if a < b:
                out[a - va:b - va] = data[a - start:b - start]
            i += 1
        return out.tobytes()

    def u32(self, va):
        return struct.unpack('<I', self.read(va, 4))[0]

    def text(self, va):
        return self.read(va, 200).split(b'\0')[0].decode('latin1')

    def find(self, value):
        """Addresses outside of the images that hold value."""
        for va, data in self.parts:
            for p in np.nonzero(np.frombuffer(data[:len(data) & ~3].tobytes(), '<u4') == value)[0]:
                at = va + 4 * int(p)
                if not 0x400000 <= at < 0x1800000:
                    yield at

    def imports(self):
        found = {}
        for base in IMAGES:
            head = self.read(base, 0x400)
            if head[:2] != b'MZ':
                continue
            at = struct.unpack_from('<I', head, struct.unpack_from('<I', head, 0x3C)[0] + 128)[0]
            while at:
                names, _, _, dll, slots = struct.unpack('<5I', self.read(base + at, 20))
                at += 20
                if not slots:
                    break
                k = 0
                while self.u32(base + slots + 4 * k) and self.u32(base + (names or slots) + 4 * k):
                    name, target = self.u32(base + (names or slots) + 4 * k), self.u32(base + slots + 4 * k)
                    if target >= IMPORTS:
                        found[target] = self.text(base + name + 2) if name < 0x2000000 else '?'
                    k += 1
        return found


class Stopped(RuntimeError):
    pass


class Machine:
    def __init__(self, path):
        import unicorn
        from unicorn import x86_const as x
        self.x, self.unicorn, self.recording = x, unicorn, Recording(path)
        uc = self.uc = unicorn.Uc(unicorn.UC_ARCH_X86, unicorn.UC_MODE_32)
        self.mapped, self.heap, self.blocks, self.fault = set(), HEAP, {}, None
        for va, size in ((STACK - 0x100000, 0x100000), (STOP, 0x1000), (0, 0x1000), (IMPORTS, 0x10000), (HEAP, HEAP_BYTES)):
            self.map(va, size)
        uc.hook_add(unicorn.UC_HOOK_MEM_UNMAPPED, self.miss)
        self.names = self.recording.imports()
        for va, name in self.names.items():
            uc.mem_write(va, b'\xC2' + bytes([4 * ARGUMENTS[name], 0]) if name in ARGUMENTS else b'\xF4')
        uc.hook_add(unicorn.UC_HOOK_BLOCK, self.imported, None, IMPORTS, IMPORTS + 0xFFFF)

    def map(self, va, size):
        self.uc.mem_map(va, size)
        self.mapped.update(range(va >> 12, va + size >> 12))

    def page(self, number):
        if number not in self.mapped:
            self.map(number << 12, 4096)
            self.uc.mem_write(number << 12, self.recording.read(number << 12, 4096))

    def miss(self, uc, access, va, size, value, data):
        if access == self.unicorn.UC_MEM_FETCH_UNMAPPED and not any(self.recording.read(va & ~4095, 4096)):
            self.fault = f'fetch at {va:08X}'
            return False
        for number in range(va >> 12, (va + max(size, 1) - 1 >> 12) + 1):
            self.page(number)
        return True

    def allocate(self, size, align=16):
        at = self.heap + align - 1 & -align
        self.heap = at + size
        if self.heap > HEAP + HEAP_BYTES:
            raise Stopped('heap')
        self.blocks[at] = size
        return at

    def imported(self, uc, va, size, data):
        name = self.names.get(va, '?')
        _, a, b, c, _ = struct.unpack('<5I', uc.mem_read(uc.reg_read(self.x.UC_X86_REG_ESP), 20))
        result = 1
        if name == 'HeapAlloc':
            result = self.allocate(c)
        elif name == 'VirtualAlloc':
            result = a or self.allocate(b + 0xFFFF, 0x10000)
        elif name == 'HeapSize':
            result = self.blocks.get(c, 0x1000)
        elif name in ('InterlockedIncrement', 'InterlockedDecrement'):
            result = self.u32(a) + (1 if name == 'InterlockedIncrement' else -1) & 0xFFFFFFFF
            self.write(a, struct.pack('<I', result))
        elif name == 'InterlockedExchange':
            result = self.u32(a)
            self.write(a, struct.pack('<I', b))
        elif name not in ARGUMENTS:
            self.fault = 'import ' + name
        uc.reg_write(self.x.UC_X86_REG_EAX, result)

    def read(self, va, size):
        for number in range(va >> 12, (va + max(size, 1) - 1 >> 12) + 1):
            self.page(number)
        return bytes(self.uc.mem_read(va, size))

    def write(self, va, data):
        for number in range(va >> 12, (va + max(len(data), 1) - 1 >> 12) + 1):
            self.page(number)
        self.uc.mem_write(va, data)

    def words(self, va, count):
        return struct.unpack(f'<{count}I', self.read(va, 4 * count))

    def u32(self, va):
        return self.words(va, 1)[0]

    def put(self, va, *values):
        self.write(va, struct.pack(f'<{len(values)}I', *(v & 0xFFFFFFFF for v in values)))

    def simple_allocator(self, allocate, release):
        """cdecl allocate(bytes) takes the next piece of the heap filled with 0xCD, release(address) does nothing."""
        self.map(HEAP - 0x1000, 0x1000)
        self.put(HEAP - 16, HEAP + HEAP_BYTES // 2)
        code = bytes.fromhex('57518B4C240C83C11F83E1F0A1') + struct.pack('<I', HEAP - 16) + bytes.fromhex('8D3C08893D') + struct.pack('<I', HEAP - 16)
        code += bytes.fromhex('8BF850B0CDF3AA58595FC3')
        for va in allocate:
            self.write(va, code)
        self.write(release, bytes([0xC3]))

    def call(self, va, ecx, *arguments):
        """A thiscall; what it pops. Stopped when it leaves the recorded or known code."""
        x, uc = self.x, self.uc
        esp = STACK - 0x1000 - 4 * (len(arguments) + 1)
        self.put(esp, STOP, *arguments)
        for name in ('EAX', 'EBX', 'EDX', 'EBP', 'ESI', 'EDI'):
            uc.reg_write(getattr(x, 'UC_X86_REG_' + name), 0)
        uc.reg_write(x.UC_X86_REG_ESP, esp)
        uc.reg_write(x.UC_X86_REG_ECX, ecx)
        uc.reg_write(x.UC_X86_REG_EFLAGS, 2)
        uc.reg_write(x.UC_X86_REG_FPCW, 0x0C7F)
        self.fault = None
        try:
            uc.emu_start(va, STOP)
        except self.unicorn.UcError as error:
            raise Stopped(f'{error} at {uc.reg_read(x.UC_X86_REG_EIP):08X}, {self.fault}') from None
        if self.fault:
            raise Stopped(self.fault)
        return uc.reg_read(x.UC_X86_REG_ESP) - esp - 4
