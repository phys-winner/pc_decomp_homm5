"""Guest addresses with a separate displacement, and ESP as a 64-bit local (text pass over transformed lifted C).

`MEM32(esi + 0x10)` adds the displacement modulo 2^32 before the guest base, so each access costs an `add` and the
optimiser cannot tell two fields of one object apart. This pass writes the displacement as its own macro argument:

    MEM32(esi + 0x10)            -> MEM32_AT(esi, 0x10)
    MEM8(eax + ecx * 4 - 0x8)    -> MEM8_AT(eax + ecx * 4, -0x8)
    *(float*)ADDR(esp + 0x14)    -> *(float*)ADDR_SP(esp, 0x14)

A negative displacement stays in the old form unless its base is ESP, or EBP in a body that sets EBP to ESP (a frame):
[eax - 4] with eax = 0 faults on x86 and must not reach the bytes below the guest window.

The macros (android/runtime/recomp_types.h) decide what it means: with RECOMP_FLAT_DISP the displacement is added to
the host address, without it the sum is the old one. |displacement| <= 64 KiB only: such a sum wraps only into guest
addresses that are never accessible, so the two forms name the same byte in every access that does not fault.

ESP: with RECOMP_WIDE_STACK the local copy has 64 bits and always holds a zero-extended guest address. Updates by a
small constant cannot wrap for an accessible stack; every other update is cast to 32 bits here.
No statement is added or removed and no condition changes: PGO hashes stay.
"""
import re

REG = r"(?:e[a-d]x|e[sd]i|ebp|esp)"
TERM = rf"{REG}(?: \* [1248])?"
NUMBER = r"(?:0x[0-9A-Fa-f]+|\d+)u?"
LIMIT = 0x10000
ACCESS = re.compile(rf"\b(MEM(?:8|16|32|64|F|D)|ADDR)\(({TERM}(?: \+ {TERM})?)(?: ([+-]) (?:\(-({NUMBER})\)|({NUMBER})))?\)")
ESP_WRITE = re.compile(r"(?<![\w.>])esp\s*([-+*/&|^]|<<|>>)?=(?!=)\s*([^;{}]*);")
ESP_STEP = re.compile(rf"esp [+-] ({NUMBER})")
ESP_MASK = re.compile(rf"esp & {NUMBER}")
WORD_ESP = re.compile(r"\besp\b")


def number(text):
    return int(text.rstrip("u"), 0)


FUNCTION = re.compile(r"^(?:static |__attribute__\(\([^\n]*\)\) ?)*void \w+\([^)\n]*\) \{\r?$", re.M)
FRAME = re.compile(r"\bebp = esp;")


def _access(match, frame):
    kind, base, sign, neg, value = match.groups()
    disp = 0
    if sign:
        disp = (number(value) if value else -number(neg)) * (-1 if sign == "-" else 1)
        if disp >= 0xFFFF0000:
            disp -= 1 << 32
        if abs(disp) > LIMIT:
            return match[0]
    if base == "esp":
        return f"{kind}_SP(esp, {disp:#x})" if disp >= 0 else f"{kind}_SP(esp, -{-disp:#x})"
    if not sign or disp < 0 and not (frame and base == "ebp"):
        return match[0]
    return f"{kind}_AT({base}, {disp:#x})" if disp >= 0 else f"{kind}_AT({base}, -{-disp:#x})"


def _write(match):
    op, rhs = match.groups()
    rhs = rhs.strip()
    if op in ("+", "-"):
        if re.fullmatch(NUMBER, rhs) and number(rhs) <= LIMIT * 16:
            return match[0]
        return f"esp = (uint32_t)(esp {op} ({rhs}));"
    if op:
        return f"esp = (uint32_t)(esp {op} ({rhs}));"
    if rhs.startswith("(uint32_t)"):
        return match[0]
    step = ESP_STEP.fullmatch(rhs)
    if (step and number(step[1]) <= LIMIT * 16) or ESP_MASK.fullmatch(rhs) or rhs == "POP32_VAL(esp)" or \
            not WORD_ESP.search(re.sub(r"_(?:SP|AT)\((?:[^()]|\([^()]*\))*\)", "", rhs)):
        return match[0]
    return f"esp = (uint32_t)({rhs});"


def fold_addresses(text):
    """bytes -> bytes; safe on text it has already changed."""
    source = text.decode("latin1")
    starts = [match.start() for match in FUNCTION.finditer(source)] + [len(source)]
    parts = [source[:starts[0]]]
    for start, end in zip(starts, starts[1:]):
        body = source[start:end]
        frame = bool(FRAME.search(body))
        parts.append(ACCESS.sub(lambda match: _access(match, frame), body))
    source = "".join(parts)
    return ESP_WRITE.sub(_write, source).encode("latin1")
