"""Merge lifted entries that fall into one shared labeled guest body.

build_android.transform_source runs this last, on the bytes it is about to
compile. Each kept sub_* symbol becomes a noinline wrapper. One static helper
holds the shared labels. The wrapper hides its entry index from IPSCCP with an
empty asm constraint (this NDK clang ignores the GCC noclone attribute) and
executes another empty asm after the call so the call is not a tail call: a
crash in the helper still has the sub_* frame for llvm-symbolizer.

Only a profile-cold member is rewritten (every counter zero). Hot members stay
byte-identical, so their profile hashes stay valid. Rewritten functions are
marked no_profile_instrument_function, which is the existing stale-profile
hook, and their zero records are dropped from a copy of the profile.

A second pass, dedup_constants, merges engine functions whose bodies match
once labels and immediates are canonicalized. Varying immediates become
lookups in a per-entry table. That keeps the clang region-counter layout, so
a hot group reuses the members' function hash with counters summed. Cold
groups use the same no_profile hook as the labeled-body pass.
"""

import hashlib
import json
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MIN_BODY = 256
# Keep frequently executed bodies specialized. Training profiles are normalized
# back to the retained baseline's scale, so this is not a duration-based list.
CONSTANT_HOT_COUNT = 100_000


def constant_profile_hot(record, threshold=CONSTANT_HOT_COUNT):
    return bool(record and record[2] and max(record[2]) >= threshold)

_FUNC = re.compile(rb"(?m)^void (sub_([0-9A-F]{8}))\(void\) \{\r?$")
_END = re.compile(rb"\n\}\r?\n")
_LABEL = re.compile(rb"(?m)^(L_[0-9A-F]{8}):")
_ENTER = re.compile(rb"^RECOMP_ENTER\(0x([0-9A-F]{8})u\);$")
_GOTO = re.compile(rb"^goto (L_[0-9A-F]{8});$")
_X87 = re.compile(rb"^X87_CHECK_ENTER\(\);((?: X87_GPOP\([^;]*\);)*) ?$")
_BAD_STATIC = re.compile(rb"\bstatic\b(?!\s+void\s*\*\s*const\b)(?!\s+const\b)")
_ZERO_LINE = re.compile(r"^  (.+): \(Max = 0 Sum = (\d+)\)$")
_EDITIONS = ("toe", "vanilla", "hof")

_ZEROS = {}
_COMMON_COLD = None
# Hot constant-dedup helpers that still need a profile record. Each item is
# name, func hash, summed counters, value-profile tail, member names.
PROFILE_ADDITIONS = []


class _Fn:
    __slots__ = ("name", "addr", "start", "end", "label", "prologue", "goto", "gpops", "has_x87", "body_hash")

    def __init__(self, name, addr, start, end, label, prologue, goto, gpops, has_x87, body_hash):
        self.name = name
        self.addr = addr
        self.start = start
        self.end = end
        self.label = label
        self.prologue = prologue
        self.goto = goto
        self.gpops = gpops
        self.has_x87 = has_x87
        self.body_hash = body_hash


def _entry_line(line, addr, labels):
    stripped = line.strip()
    if stripped == b"":
        return True
    match = _ENTER.fullmatch(stripped)
    if match:
        return match.group(1).decode() == addr
    match = _GOTO.fullmatch(stripped)
    if match:
        return match.group(1) in labels
    return _X87.fullmatch(stripped) is not None


def _parse_suffix(lines, addr, labels, shared):
    """Peel a trailing entry suffix. None when the remainder is not one entry."""
    index = len(lines)
    while index > 0 and _entry_line(lines[index - 1], addr, labels):
        index -= 1
    enter = goto = None
    gpops = b""
    has_x87 = False
    for line in lines[index:]:
        stripped = line.strip()
        if stripped == b"":
            continue
        if _ENTER.fullmatch(stripped):
            if enter is not None:
                return None
            enter = stripped
            continue
        match = _GOTO.fullmatch(stripped)
        if match:
            if goto is not None:
                return None
            goto = match.group(1).decode()
            continue
        match = _X87.fullmatch(stripped)
        if match:
            if has_x87:
                return None
            has_x87 = True
            gpops = match.group(1).strip()
            continue
        return None
    if enter is None:
        return None
    if goto is None:
        first = _LABEL.match(shared)
        if first is None or first.group(1).decode()[-8:] != addr:
            return None
    return b"".join(lines[:index]), goto, gpops, has_x87


def _functions(text):
    found = []
    position = 0
    for match in _FUNC.finditer(text):
        if match.start() < position:
            continue
        end_match = _END.search(text, match.end())
        if end_match is None:
            break
        end = end_match.end()
        position = end
        begin = match.end()
        if text[begin:begin + 1] == b"\n":
            begin += 1
        region = text[begin:end]
        label = _LABEL.search(region)
        if label is None:
            continue
        shared = region[label.start():]
        labels = {item for item in _LABEL.findall(shared)}
        parsed = _parse_suffix(region[:label.start()].splitlines(keepends=True), match.group(2).decode(), labels, shared)
        if parsed is None:
            continue
        prologue, goto, gpops, has_x87 = parsed
        found.append(_Fn(
            match.group(1).decode(), match.group(2).decode(), match.start(), end,
            begin + label.start(), prologue, goto, gpops, has_x87, hashlib.sha256(shared).digest()))
    return found


def _line(text, newline):
    return text.encode() + newline


def _helper(name, prologue, body, members, has_x87, newline):
    lines = [
        _line("__attribute__((noinline, not_tail_called, no_profile_instrument_function))", newline),
        _line("static void %s(uint32_t h5_dedup_entry) {" % name, newline),
    ]
    if prologue and not prologue.endswith(newline):
        prologue += newline
    blob = b"".join(lines) + prologue
    if has_x87:
        blob += _line("    X87_CHECK_ENTER();", newline)
    blob += _line("    switch (h5_dedup_entry) {", newline)
    for index, member in enumerate(members):
        blob += _line("    case %du:" % index, newline)
        blob += _line("        RECOMP_ENTER(0x%su);" % member.addr, newline)
        if member.gpops:
            blob += _line("        %s" % member.gpops.decode(), newline)
        if member.goto:
            blob += _line("        goto %s;" % member.goto, newline)
        else:
            blob += _line("        break;", newline)
    blob += _line("    default:", newline)
    blob += _line("        __builtin_unreachable();", newline)
    blob += _line("    }", newline)
    return blob + body


def _wrapper(name, helper, index, newline):
    return b"".join([
        _line("__attribute__((noinline, no_profile_instrument_function))", newline),
        _line("void %s(void) {" % name, newline),
        _line("    uint32_t h5_dedup_entry = %du;" % index, newline),
        _line('    __asm__ volatile("" : "+r"(h5_dedup_entry));', newline),
        _line("    %s(h5_dedup_entry);" % helper, newline),
        _line('    __asm__ volatile("");', newline),
        _line("}", newline),
    ])


def _apply(text, pieces):
    parts = []
    cursor = len(text)
    for start, end, replacement in sorted(pieces, key=lambda item: item[0], reverse=True):
        parts.append(text[end:cursor])
        parts.append(replacement)
        cursor = start
    parts.append(text[:cursor])
    parts.reverse()
    return b"".join(parts)


def dedup_source(text, cold, exclude=(), min_body=MIN_BODY):
    """Return (bytes, info). `cold` is the set of function names whose profile
    counters are all zero. `exclude` is never rewritten. A group smaller than
    `min_body` bytes of shared source is left alone."""
    cold = set(cold)
    exclude = set(exclude)
    newline = b"\r\n" if b"\r\n" in text else b"\n"
    counts = Counter()
    buckets = {}
    for function in _functions(text):
        buckets.setdefault((function.body_hash, function.prologue), []).append(function)
    pieces = []
    rewritten = []
    for members in buckets.values():
        if len(members) < 2:
            continue
        counts["candidate_groups"] += 1
        sample = members[0]
        body = text[sample.label:sample.end]
        if b"RECOMP_EH_" in body or b"_setjmp" in body or b"RECOMP_EH_" in sample.prologue:
            counts["skipped_eh"] += 1
            continue
        if _BAD_STATIC.search(body) or _BAD_STATIC.search(sample.prologue):
            counts["skipped_static"] += 1
            continue
        if len(body) < min_body:
            counts["skipped_small"] += 1
            continue
        eligible = [member for member in members if member.name in cold and member.name not in exclude]
        if len(eligible) < 2:
            if any(member.name not in cold for member in members):
                counts["skipped_hot"] += 1
            else:
                counts["skipped_exclude"] += 1
            continue
        eligible.sort(key=lambda member: member.addr)
        helper = "h5_dedup_%s" % eligible[0].addr
        has_x87 = any(member.has_x87 for member in eligible)
        helper_bytes = _helper(helper, sample.prologue, body, eligible, has_x87, newline)
        # Source wrappers are larger than the code they compile to (the probe
        # wrapper was 24 bytes). Charge a fixed overhead per entry and keep the
        # group when the duplicated labeled body exceeds it.
        if (len(eligible) - 1) * len(body) <= len(eligible) * 96:
            counts["skipped_grew"] += 1
            continue
        earliest = min(eligible, key=lambda member: member.start)
        group_pieces = []
        new_size = 0
        old_size = 0
        for index, member in enumerate(eligible):
            replacement = _wrapper(member.name, helper, index, newline)
            if member is earliest:
                replacement = helper_bytes + replacement
            group_pieces.append((member.start, member.end, replacement))
            new_size += len(replacement)
            old_size += member.end - member.start
        pieces.extend(group_pieces)
        rewritten.extend(member.name for member in eligible)
        counts["groups"] += 1
        counts["functions"] += len(eligible)
        counts["bytes_before"] += old_size
        counts["bytes_after"] += new_size
        counts["kept_out"] += len(members) - len(eligible)
    info = {"rewritten": rewritten, "counts": {key: int(value) for key, value in counts.items()}}
    if not pieces:
        return text, info
    return _apply(text, pieces), info


def parse_zero_names(text):
    """Names from `llvm-profdata show --list-below-cutoff --value-cutoff=1`."""
    names = set()
    for line in text.splitlines():
        match = _ZERO_LINE.match(line)
        if match and match.group(2) == "0":
            names.add(match.group(1))
    return names


def _sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def _profdata():
    from android_tools import TOOLCHAIN
    tool = TOOLCHAIN / "bin/llvm-profdata.exe"
    if not tool.is_file():
        tool = TOOLCHAIN / "bin/llvm-profdata"
    if not tool.is_file():
        raise SystemExit("llvm-profdata is not in the NDK toolchain")
    return tool


def profile_path(root, edition):
    folder = "pgo" if edition == "toe" else "pgo-" + edition
    return Path(root) / "build" / folder / "homm5.profdata"


def zero_names(profile):
    """Function names whose maximum counter in `profile` is zero. Cached beside
    the profiles under build/pgo-dedup. A missing profile yields an empty set.
    A failing llvm-profdata invocation is an error."""
    profile = Path(profile)
    key = str(profile.resolve()) if profile.exists() else str(profile)
    if key in _ZEROS:
        return _ZEROS[key]
    if not profile.is_file():
        _ZEROS[key] = set()
        return _ZEROS[key]
    digest = _sha256(profile)[:16]
    cache = profile.parent.parent / "pgo-dedup" / ("zeros-%s.txt" % digest)
    if cache.is_file():
        names = parse_zero_names(cache.read_text(encoding="utf-8"))
        _ZEROS[key] = names
        return names
    result = subprocess.run([str(_profdata()), "show", "--list-below-cutoff", "--value-cutoff=1", str(profile)],
                            capture_output=True, text=True, encoding="utf-8", errors="replace")
    if result.returncode:
        raise SystemExit("llvm-profdata --list-below-cutoff failed:\n" + result.stderr[-2000:])
    if not result.stdout.startswith("The list of functions"):
        raise SystemExit("llvm-profdata zero list has an unexpected header")
    cache.parent.mkdir(parents=True, exist_ok=True)
    cache.write_text(result.stdout, encoding="utf-8", newline="\n")
    names = parse_zero_names(result.stdout)
    _ZEROS[key] = names
    return names


def cold_set(root, edition, module):
    """Names this transform may rewrite. Shared-library modules use the names
    that are cold in every engine, so the transformed bytes stay identical."""
    global _COMMON_COLD
    from common_lib import CANDIDATE_MODULES
    if module in CANDIDATE_MODULES:
        if _COMMON_COLD is None:
            present = [zero_names(profile_path(root, item)) for item in _EDITIONS]
            _COMMON_COLD = set.intersection(*present) if present else set()
        return _COMMON_COLD
    return zero_names(profile_path(root, edition))


def _as_bytes(line):
    if isinstance(line, str):
        line = line.encode()
    return line if line.endswith(b"\n") else line + b"\n"


def iter_profile_records(data):
    """Yield (name, raw record) from `llvm-profdata show --text` bytes.

    A record starts at the line before `# Func Hash:`. The preamble before the
    first record is yielded first, with name None. Splitting on that marker
    keeps value-profile sections attached to the function they belong to.
    """
    lines = data.splitlines(keepends=True) if isinstance(data, bytes) else data
    current = None
    buf = []
    started = False
    for line in lines:
        line = _as_bytes(line)
        if line.strip() != b"# Func Hash:":
            buf.append(line)
            continue
        name_at = next((index for index in range(len(buf) - 1, -1, -1) if buf[index].strip()), None)
        if name_at is None:
            raise ValueError("profile text has a function hash without a name")
        name = buf[name_at].strip().decode("ascii")
        if not started:
            preamble = b"".join(buf[:name_at])
            if preamble.strip():
                yield None, preamble
            started = True
        elif current is not None:
            yield current, b"".join(buf[:name_at])
        current = name
        buf = [buf[name_at], line]
    if not started:
        yield None, b"".join(buf)
        return
    if current is not None:
        yield current, b"".join(buf)


def filter_profile_text(data, drop):
    """Profile text with exactly the named function records removed."""
    parts = []
    for name, record in iter_profile_records(data):
        if name is not None and name in drop:
            continue
        parts.append(record)
    return b"".join(parts)


_STRING = re.compile(rb'"(?:\\.|[^"\\])*"')
_COMMENT = re.compile(rb"/\*.*?\*/", re.S)
_WS = re.compile(rb"\s+")
_TOKEN = re.compile(rb"\bL_[0-9A-F]{8}\b|\b0x[0-9A-F]+(?:ull|llu|ul|lu|u|l)?\b", re.I)


def clear_additions():
    PROFILE_ADDITIONS.clear()


def _blank_comments(body):
    chars = bytearray(body)
    for match in _COMMENT.finditer(body):
        chars[match.start():match.end()] = b" " * (match.end() - match.start())
    return chars


def _in_ranges(pos, ranges):
    lo, hi = 0, len(ranges)
    while lo < hi:
        mid = (lo + hi) // 2
        start, end = ranges[mid]
        if pos < start:
            hi = mid
        elif pos >= end:
            lo = mid + 1
        else:
            return True
    return False


def _analyze(body):
    """Return (canonical key, immediate tokens, spans in `body`).

    Comments are blanked first so instruction addresses in them are not
    immediates. Spans point at the original bytes.
    """
    blank = bytes(_blank_comments(body))
    strings = [(match.start(), match.end()) for match in _STRING.finditer(blank)]
    labels = {}
    tokens = []
    spans = []
    parts = []
    pos = 0
    immediate = 0
    for match in _TOKEN.finditer(blank):
        if _in_ranges(match.start(), strings):
            continue
        parts.append(blank[pos:match.start()])
        token = bytes(match.group(0))
        if token[:2] in (b"L_", b"l_"):
            if token not in labels:
                labels[token] = b"L_%d" % len(labels)
            parts.append(labels[token])
        else:
            parts.append(b"C_%d" % immediate)
            immediate += 1
            tokens.append(token)
            spans.append((match.start(), match.end()))
        pos = match.end()
    parts.append(blank[pos:])
    canon = _WS.sub(b" ", b"".join(parts).replace(b"\r\n", b"\n"))
    return canon, tokens, spans


def _parse_imm(token):
    text = token.decode("ascii").lower()
    for suffix in ("ull", "llu", "ul", "lu", "u", "l"):
        if text.endswith(suffix):
            text = text[:-len(suffix)]
            break
    return int(text, 16)


def _illegal_immediate(body, start):
    """True when the immediate is not a replaceable expression."""
    index = start - 1
    while index >= 0 and body[index:index + 1] in b" \t\r\n":
        index -= 1
    if index >= 0 and body[index:index + 1] in b"[":
        return True
    window = body[max(0, start - 16):start]
    return re.search(br"\bcase\s*$", window) is not None or re.search(br"#\s*$", window) is not None


def _worth(count, code_len, varying):
    """Machine-code estimate: keep a group only when the copies it removes
    outweigh wrappers, extra lookups and the immediate table."""
    text = max(code_len // 4, 16)
    benefit = (count - 1) * text
    cost = count * 32 + varying * 12 + count * varying * 4
    return benefit > cost


def _counter_list(record):
    func_hash, number, values, tail = record
    if values is None:
        return [0] * number
    return list(values)


def _constant_helper(name, body, newline, profiled, table):
    attribute = "noinline, not_tail_called"
    if not profiled:
        attribute += ", no_profile_instrument_function"
    lines = []
    if table is not None:
        rows, wide = table
        kind = "uint64_t" if wide else "uint32_t"
        suffix = "ull" if wide else "u"
        lines.append(_line("__attribute__((unused)) static const %s %s[%d][%d] = {"
                           % (kind, "h5k_" + name[len("h5_cdedup_"):], len(rows), len(rows[0])), newline))
        for row in rows:
            cells = ", ".join("0x%X%s" % (value, suffix) for value in row)
            lines.append(_line("    {%s}," % cells, newline))
        lines.append(_line("};", newline))
        signature = "static void %s(__attribute__((unused)) uint32_t h5_dedup_entry) {" % name
    else:
        signature = "static void %s(void) {" % name
    lines.append(_line("__attribute__((%s))" % attribute, newline))
    lines.append(_line(signature, newline))
    if body and not body.endswith(newline):
        body += newline
    return b"".join(lines) + body + _line("}", newline)


def _constant_wrapper(name, helper, index, newline, varying):
    lines = [
        _line("__attribute__((noinline, no_profile_instrument_function))", newline),
        _line("void %s(void) {" % name, newline),
    ]
    if varying:
        lines.append(_line("    uint32_t h5_dedup_entry = %du;" % index, newline))
        lines.append(_line('    __asm__ volatile("" : "+r"(h5_dedup_entry));', newline))
        lines.append(_line("    %s(h5_dedup_entry);" % helper, newline))
    else:
        lines.append(_line("    %s();" % helper, newline))
    lines.append(_line('    __asm__ volatile("");', newline))
    lines.append(_line("}", newline))
    return b"".join(lines)


def dedup_constants(text, cold, records, exclude=(), filename="tu.c", min_body=MIN_BODY, economy=True):
    """Merge functions that differ only by label names and immediates.

    `cold` is the zero-counter name set. `records` maps a name to
    (func_hash, num_counters, values or None for all zeros, value-profile tail).
    A group with any hot member is rewritten only when every member shares one
    hash and counter count; the summed counters are queued for the profile.
    Returns (bytes, info).
    """
    cold = set(cold)
    exclude = set(exclude)
    filename = Path(filename).name
    newline = b"\r\n" if b"\r\n" in text else b"\n"
    counts = Counter()
    buckets = {}
    position = 0
    for match in _FUNC.finditer(text):
        if match.start() < position:
            continue
        end_match = _END.search(text, match.end())
        if end_match is None:
            break
        end = end_match.end()
        position = end
        interior = text[match.end():end_match.start()]
        if b"h5_cdedup_" in interior or b"h5_dedup_entry" in interior:
            continue
        canon, tokens, spans = _analyze(interior)
        buckets.setdefault(hashlib.sha256(canon).digest(), []).append({
            "name": match.group(1).decode(),
            "addr": match.group(2).decode(),
            "start": match.start(),
            "end": end,
            "interior": interior,
            "tokens": tokens,
            "spans": spans,
            "code_len": len(canon),
        })
    pieces = []
    rewritten = []
    for members in buckets.values():
        if len(members) < 2:
            continue
        counts["cd_candidates"] += 1
        kept = []
        for member in members:
            name = member["name"]
            if name in exclude:
                continue
            if records is not None and (records.is_hot(name) if hasattr(records, "is_hot") else
                                        constant_profile_hot(records.get(name))):
                counts["cd_preserved_profile_hot"] += 1
                continue
            kept.append(member)
        if len(kept) < 2:
            counts["cd_skipped_exclude"] += 1
            continue
        sample = kept[0]["interior"]
        if b"RECOMP_EH_" in sample or b"_setjmp" in sample:
            counts["cd_skipped_eh"] += 1
            continue
        if any(_BAD_STATIC.search(member["interior"]) for member in kept):
            counts["cd_skipped_static"] += 1
            continue
        if min(len(member["interior"]) for member in kept) < min_body:
            counts["cd_skipped_small"] += 1
            continue
        kept.sort(key=lambda member: member["addr"])
        width = len(kept[0]["tokens"])
        if any(len(member["tokens"]) != width or len(member["spans"]) != width for member in kept):
            counts["cd_skipped_shape"] += 1
            continue
        parsed = []
        bad = False
        for member in kept:
            try:
                parsed.append([_parse_imm(token) for token in member["tokens"]])
            except ValueError:
                bad = True
                break
        if bad:
            counts["cd_skipped_shape"] += 1
            continue
        varying = [index for index in range(width) if any(row[index] != parsed[0][index] for row in parsed[1:])]
        template = kept[0]
        strings = [(match.start(), match.end()) for match in _STRING.finditer(bytes(_blank_comments(template["interior"])))]
        if any(_in_ranges(template["spans"][index][0], strings) or
               _illegal_immediate(template["interior"], template["spans"][index][0]) for index in varying):
            counts["cd_skipped_const"] += 1
            continue
        if economy and not _worth(len(kept), template["code_len"], len(varying)):
            counts["cd_skipped_grew"] += 1
            continue
        hot = [member for member in kept if member["name"] not in cold]
        profiled = False
        if hot:
            loaded = []
            missing = False
            for member in kept:
                record = records.get(member["name"]) if records is not None else None
                if record is None:
                    missing = True
                    break
                loaded.append(record)
            if missing:
                counts["cd_skipped_record"] += 1
                continue
            hashes = {record[0] for record in loaded}
            numbers = {record[1] for record in loaded}
            tails = {record[3] for record in loaded}
            if len(hashes) != 1 or len(numbers) != 1:
                counts["cd_skipped_hash"] += 1
                continue
            if any(tails) and len(tails) != 1:
                counts["cd_skipped_values"] += 1
                continue
            summed = [0] * loaded[0][1]
            for record in loaded:
                for index, value in enumerate(_counter_list(record)):
                    summed[index] = (summed[index] + value) & ((1 << 64) - 1)
            profiled = True
        else:
            summed = None
        helper = "h5_cdedup_%s" % kept[0]["addr"]
        wide = any(value > 0xFFFFFFFF for row in parsed for value in (row[index] for index in varying))
        rows = [[row[index] for index in varying] for row in parsed] if varying else None
        body = bytearray(template["interior"])
        for slot, index in enumerate(reversed(varying)):
            start, end = template["spans"][index]
            body[start:end] = ("h5k_%s[h5_dedup_entry][%d]" % (kept[0]["addr"], len(varying) - 1 - slot)).encode()
        helper_bytes = _constant_helper(helper, bytes(body), newline, profiled, (rows, wide) if rows else None)
        earliest = min(kept, key=lambda member: member["start"])
        old_size = 0
        new_size = 0
        for index, member in enumerate(kept):
            replacement = _constant_wrapper(member["name"], helper, index, newline, bool(varying))
            if member is earliest:
                replacement = helper_bytes + replacement
            pieces.append((member["start"], member["end"], replacement))
            old_size += member["end"] - member["start"]
            new_size += len(replacement)
        if profiled:
            tail = loaded[0][3]
            PROFILE_ADDITIONS.append({
                "name": "%s:%s" % (filename, helper),
                "hash": loaded[0][0],
                "counters": summed,
                "tail": tail,
                "members": [member["name"] for member in kept],
            })
            counts["cd_hot_groups"] += 1
        else:
            counts["cd_cold_groups"] += 1
        rewritten.extend(member["name"] for member in kept)
        counts["cd_groups"] += 1
        counts["cd_functions"] += len(kept)
        counts["cd_bytes_before"] += old_size
        counts["cd_bytes_after"] += new_size
        counts["cd_varying"] += len(varying) * len(kept)
    info = {"rewritten": rewritten, "counts": {key: int(value) for key, value in counts.items()}}
    if not pieces:
        return text, info
    return _apply(text, pieces), info


def parse_prof_record(raw):
    """Return (func_hash, num_counters, values or None, tail) from one text record."""
    if isinstance(raw, bytes):
        raw = raw.decode("ascii", "replace")
    lines = raw.splitlines()
    try:
        hash_at = lines.index("# Func Hash:")
        func_hash = int(lines[hash_at + 1])
        num_at = lines.index("# Num Counters:")
        number = int(lines[num_at + 1])
        value_at = lines.index("# Counter Values:")
    except (ValueError, IndexError):
        return None
    values = []
    index = value_at + 1
    while index < len(lines) and len(values) < number:
        line = lines[index].strip()
        index += 1
        if not line:
            continue
        if line.startswith("#"):
            index -= 1
            break
        try:
            values.append(int(line))
        except ValueError:
            return None
    if len(values) != number:
        return None
    tail = "\n".join(lines[index:]).strip()
    if tail:
        return func_hash, number, tuple(values), tail
    if any(values):
        return func_hash, number, tuple(values), ""
    return func_hash, number, None, ""


class ProfileRecords(dict):
    """Keep name-level execution evidence separate from CFG-compatible records."""

    def __init__(self):
        super().__init__()
        self.hot_names = set()

    def add(self, name, record):
        if constant_profile_hot(record):
            self.hot_names.add(name)
        if name not in self:
            self[name] = record
        elif self[name] != record:
            # There is no unique layout to use for helper profile synthesis.
            # Incompatible variants must never be silently summed or selected.
            self[name] = None

    def is_hot(self, name):
        return name in self.hot_names


def load_profile_records(profile):
    """Name -> record for every `sub_*` in an indexed profile. Zeros store no value tuple."""
    profile = Path(profile)
    if not profile.is_file():
        return {}
    tool = str(_profdata())
    show = subprocess.Popen([tool, "show", "--text", "--all-functions", str(profile)], stdout=subprocess.PIPE)
    records = ProfileRecords()
    try:
        for name, raw in iter_profile_records(show.stdout):
            if name is None or not name.startswith("sub_"):
                continue
            parsed = parse_prof_record(raw)
            if parsed is not None:
                records.add(name, parsed)
    finally:
        show.stdout.close()
        code = show.wait()
    if code:
        raise SystemExit("llvm-profdata show --text failed (%s)" % code)
    print("[dedup] profile index %s (%s functions)" % (profile, len(records)), file=sys.stderr, flush=True)
    return records


class ProfileIndex:
    """Loads the edition profile the first time a hot group asks for a record."""

    def __init__(self, path):
        self.path = path
        self._data = None

    def get(self, name, default=None):
        if self._data is None:
            self._data = load_profile_records(self.path)
        return self._data.get(name, default)

    def is_hot(self, name):
        if self._data is None:
            self._data = load_profile_records(self.path)
        return (self._data.is_hot(name) if hasattr(self._data, "is_hot") else
                constant_profile_hot(self._data.get(name)))


def render_addition(addition):
    lines = [addition["name"], "# Func Hash:", str(addition["hash"] & ((1 << 64) - 1)),
             "# Num Counters:", str(len(addition["counters"])), "# Counter Values:"]
    lines.extend(str(value & ((1 << 64) - 1)) for value in addition["counters"])
    text = "\n".join(lines) + "\n"
    if addition.get("tail"):
        text += addition["tail"].rstrip("\n") + "\n"
    return text.encode()


def additions_text(names):
    """Profile text for helpers whose every member is in `names`."""
    names = set(names)
    parts = []
    for addition in PROFILE_ADDITIONS:
        if set(addition["members"]) <= names:
            parts.append(render_addition(addition))
    return b"".join(parts)


def pruned_profile(source, names, root):
    """Indexed profile `source` without `names`, cached under build/pgo-dedup.

    The original profile is not modified. A later build with the same source
    hash and the same dropped names reuses the copy.
    """
    source = Path(source)
    root = Path(root)
    extra = additions_text(names)
    name_key = hashlib.sha256("\n".join(sorted(names)).encode()).hexdigest()[:16]
    extra_key = hashlib.sha256(extra).hexdigest()[:16] if extra else "none"
    source_key = _sha256(source)[:16]
    folder = root / "build/pgo-dedup" / ("use-%s-%s-%s" % (source_key, name_key, extra_key))
    destination = folder / "homm5.profdata"
    stamp = folder / "stamp.json"
    if destination.is_file() and stamp.is_file():
        meta = json.loads(stamp.read_text(encoding="utf-8"))
        if (meta.get("source") == source_key and meta.get("names") == name_key
                and meta.get("extra") == extra_key
                and meta.get("sha256") == _sha256(destination) and meta.get("dropped") == len(names)):
            return destination
    folder.mkdir(parents=True, exist_ok=True)
    tool = str(_profdata())
    text_path = folder / "homm5.proftext"
    show = subprocess.Popen([tool, "show", "--text", "--all-functions", str(source)],
                            stdout=subprocess.PIPE)
    dropped_names = set()
    dropped_records = kept = 0
    try:
        with text_path.open("wb") as handle:
            for name, record in iter_profile_records(show.stdout):
                if name is not None and name in names:
                    dropped_names.add(name)
                    dropped_records += 1
                    continue
                if name is not None:
                    kept += 1
                handle.write(record)
    finally:
        show.stdout.close()
        code = show.wait()
    if code:
        raise SystemExit("llvm-profdata show --text failed (%s)" % code)
    missing = set(names) - dropped_names
    if missing:
        sample = ", ".join(sorted(missing)[:8])
        raise SystemExit("profile prune missed %s of %s rewritten functions (%s)"
                         % (len(missing), len(names), sample))
    if extra:
        with text_path.open("ab") as handle:
            handle.write(extra)
    dropped = len(dropped_names)
    part = destination.with_suffix(".part")
    result = subprocess.run([tool, "merge", "-o", str(part), str(text_path)], capture_output=True, text=True)
    if result.returncode:
        raise SystemExit("llvm-profdata merge of the pruned profile failed:\n" + result.stderr[-3000:])
    part.replace(destination)
    text_path.unlink(missing_ok=True)
    added = extra.count(b"# Func Hash:")
    stamp.write_text(json.dumps({"source": source_key, "names": name_key, "extra": extra_key,
                                 "dropped": dropped, "added": added, "kept": kept,
                                 "sha256": _sha256(destination)}, indent=2) + "\n",
                     encoding="utf-8")
    print("[dedup] pruned profile %s (%s functions dropped, %s records, %s kept, %s helpers added)"
          % (destination, dropped, dropped_records, kept, added), file=sys.stderr, flush=True)
    return destination
