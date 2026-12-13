"""Pinned pre-repair lowering, used only to recognize exact replay shapes."""
from capstone.x86 import *
def legacy_lines(self, insn):
    m=insn.mnemonic; ops=insn.operands; lines=[]
    comment=f"/* 0x{insn.address:08X}: {insn.mnemonic} {insn.op_str} */"
    if m in ('mul', 'imul') and len(ops) == 1:
        # One operand: its width picks the registers -- AL * r8 -> AX,
        # AX * r16 -> DX:AX, EAX * r32 -> EDX:EAX. Lifting every width as
        # the 32-bit form overwrote EDX (and all of EAX) for `mul cl`.
        # CF = OF = "the high half is more than the low half's extension";
        # SF, ZF, AF and PF are undefined. The pair goes in as a literal
        # flags word, the way POPFD's does.
        a = self._fmt_read(ops[0])
        w = ops[0].size
        if w == 1 and m == 'mul':
            lines.append(f"{{ uint32_t _r = (uint32_t)LO8(eax) * (uint8_t)({a}); {comment}")
            lines.append("  SET_LO16(eax, _r); uint32_t _ov = (_r >> 8) != 0;")
        elif w == 1:
            lines.append(f"{{ int32_t _r = (int32_t)(int8_t)LO8(eax) * (int8_t)({a}); {comment}")
            lines.append("  SET_LO16(eax, (uint16_t)_r); uint32_t _ov = _r != (int8_t)_r;")
        elif w == 2 and m == 'mul':
            lines.append(f"{{ uint32_t _r = (uint32_t)LO16(eax) * (uint16_t)({a}); {comment}")
            lines.append("  SET_LO16(eax, _r); SET_LO16(edx, _r >> 16); uint32_t _ov = (_r >> 16) != 0;")
        elif w == 2:
            lines.append(f"{{ int32_t _r = (int32_t)(int16_t)LO16(eax) * (int16_t)({a}); {comment}")
            lines.append("  SET_LO16(eax, (uint16_t)_r); SET_LO16(edx, (uint16_t)(_r >> 16));"
                         " uint32_t _ov = _r != (int16_t)_r;")
        elif m == 'mul':
            lines.append(f"{{ uint64_t _r = (uint64_t)eax * (uint32_t)({a}); {comment}")
            lines.append("  eax = (uint32_t)_r; edx = (uint32_t)(_r >> 32); uint32_t _ov = edx != 0;")
        else:
            lines.append(f"{{ int64_t _r = (int64_t)(int32_t)eax * (int32_t)({a}); {comment}")
            lines.append("  eax = (uint32_t)_r; edx = (uint32_t)(_r >> 32); uint32_t _ov = _r != (int32_t)_r;")
        lines.append("  _flag_k = FK_EFLAGS; _flag_a = _ov ? 0x801u : 0u; _flag_b = 0; _cf = _ov; }")
        self._flag_state = None

    elif m == 'imul':
        if len(ops) == 2:
            a = self._fmt_read(ops[0])
            b = self._fmt_read(ops[1])
            lines.append(f"{self._fmt_write(ops[0], f'(uint32_t)((int32_t){a} * (int32_t){b})')}; {comment}")
        elif len(ops) == 3:
            b = self._fmt_read(ops[1])
            c = self._fmt_read(ops[2])
            lines.append(f"{self._fmt_write(ops[0], f'(uint32_t)((int32_t){b} * (int32_t){c})')}; {comment}")

    elif m in ('div', 'idiv'):
        if len(ops) == 1:
            divisor = self._fmt_read(ops[0])
            # Evaluate the divisor once (it may be a memory read with side effects)
            # and guard against divide-by-zero. On real x86 a zero divisor raises
            # #DE; the original relied on never hitting it (or caught it via SEH),
            # so producing 0 and continuing is the safe recomp behaviour instead of
            # crashing the host process (e.g. degenerate spans / z=0 in the
            # perspective-divide texture mappers).
            #
            # The width picks the registers: AX / r8 -> AL, AH; DX:AX / r16 ->
            # AX, DX; EDX:EAX / r32 -> EAX, EDX. `div cl` lifted as the 32-bit
            # form overwrote EDX, and SimCity 2000 kept a pointer there.
            # Signed INT_MIN / -1 is #DE on the CPU and undefined in C, so it
            # takes the zero-divisor path too.
            w = ops[0].size
            if w == 1 and m == 'div':
                lines.append(f"{{ uint32_t _n = LO16(eax), _d = (uint8_t)({divisor}); {comment}")
                lines.append("  SET_LO16(eax, _d ? ((_n % _d) << 8) | ((_n / _d) & 0xFFu) : 0u); }")
            elif w == 1:
                lines.append(f"{{ int32_t _n = (int16_t)LO16(eax), _d = (int8_t)({divisor}); {comment}")
                lines.append("  SET_LO16(eax, _d ? (((uint32_t)(_n % _d) & 0xFFu) << 8)"
                             " | ((uint32_t)(_n / _d) & 0xFFu) : 0u); }")
            elif w == 2 and m == 'div':
                lines.append(f"{{ uint32_t _n = (LO16(edx) << 16) | LO16(eax), _d = (uint16_t)({divisor}); {comment}")
                lines.append("  SET_LO16(eax, _d ? _n / _d : 0u); SET_LO16(edx, _d ? _n % _d : 0u); }")
            elif w == 2:
                lines.append(f"{{ int32_t _n = (int32_t)((LO16(edx) << 16) | LO16(eax)), _d = (int16_t)({divisor}); {comment}")
                lines.append("  int _ok = _d && !(_d == -1 && _n == INT32_MIN);")
                lines.append("  SET_LO16(eax, _ok ? (uint32_t)(_n / _d) : 0u); SET_LO16(edx, _ok ? (uint32_t)(_n % _d) : 0u); }")
            elif m == 'div':
                lines.append(f"{{ uint64_t _dividend = ((uint64_t)edx << 32) | eax; uint32_t _dv = (uint32_t){divisor}; {comment}")
                lines.append(f"  if (_dv) {{ eax = (uint32_t)(_dividend / _dv); edx = (uint32_t)(_dividend % _dv); }}")
                lines.append(f"  else {{ eax = 0; edx = 0; }} }}")
            else:
                lines.append(f"{{ int64_t _dividend = ((int64_t)(int32_t)edx << 32) | eax; int32_t _dv = (int32_t){divisor}; {comment}")
                lines.append(f"  if (_dv && !(_dv == -1 && _dividend == INT64_MIN)) {{ eax = (uint32_t)((int32_t)(_dividend / _dv)); edx = (uint32_t)((int32_t)(_dividend % _dv)); }}")
                lines.append(f"  else {{ eax = 0; edx = 0; }} }}")

    # --- Logical ---
    elif m in ('fistp', 'fist'):
        # Round by the control word (fp_to_int), not by C's truncating cast.
        if ops and ops[0].type == X86_OP_MEM:
            addr = self._fmt_mem_addr(ops[0].mem)
            src = 'fp_pop()' if m == 'fistp' else '_st[0]'
            if ops[0].size == 2:
                lines.append(f"MEM16({addr}) = (int16_t)fp_to_int({src}); {comment}")
            elif ops[0].size == 4:
                lines.append(f"MEM32({addr}) = (uint32_t)(int32_t)fp_to_int({src}); {comment}")
            else:
                pop = ' (void)fp_pop();' if m == 'fistp' else ''
                lines.append(f"{{ int64_t _q = fp_st0_to_i64(_st[0], g_st_i64[0], _fpu_cw);{pop} "
                             f"MEM64({addr}) = (uint64_t)_q; }} {comment}")

    elif m == 'fnstsw' or m == 'fstsw':
        # The x87 status word, built from the last compare.
        #
        # MSVC's float comparison is `fcom*; fnstsw ax; test ah, 0x41; jcc`,
        # and this was a comment -- so `ah` kept whatever happened to be in
        # it. With ah = 0, `test ah, 0x41` always set ZF and the `je` was
        # always taken. In Force Commander that made sub_006AB3B0 -- a
        # convergence loop that subtracts a constant until the value crosses
        # a threshold -- spin forever, and there are 5,369 fnstsw sites in
        # that one binary, every one of them a float comparison branching on
        # a stale register.
        #
        # The compares leave EFLAGS alone, so this is the only way their
        # result reaches a branch. The status word has to be real.
        #
        # C0 is bit 8, C2 bit 10, C3 bit 14. With no NaN modelling only the
        # three ordered outcomes arise:
        #     st0 <  src -> C0=1  -> 0x0100, ah = 0x01
        #     st0 == src -> C3=1  -> 0x4000, ah = 0x40
        #     st0 >  src ->       -> 0x0000, ah = 0x00
        # which is exactly what `test ah, 0x41` is written to distinguish.
        # Unordered (a NaN operand) sets C3, C2 and C0 together: 0x4500.
        # Without it a NaN read as "equal" (C3 only), and MSVC's
        # `while (x >= 1.0) x -= 1.0` wrap loop -- which exits on C0 --
        # spun forever on x = NaN in the MxO client's frame loop.
        # An fxam result is carried as 0x10000 | its C3..C0 bits (tested as
        # >= 0x10000: the fcom "less" state is -1, which has bit 16 set) and
        # reported verbatim.
        sw = ("((_fpu_cmp >= 0x10000) ? (uint32_t)(_fpu_cmp & 0x4700) : "
              "_fpu_cmp == 2 ? 0x4500u : _fpu_cmp < 0 ? 0x0100u : "
              "_fpu_cmp == 0 ? 0x4000u : 0x0000u)")
        if ops and ops[0].type == X86_OP_REG:
            lines.append(f"eax = (eax & 0xFFFF0000u) | {sw}; {comment}")
        elif ops and ops[0].type == X86_OP_MEM:
            addr = self._fmt_mem_addr(ops[0].mem)
            lines.append(f"MEM16({addr}) = (uint16_t){sw}; {comment}")
        else:
            lines.append(f"eax = (eax & 0xFFFF0000u) | {sw}; {comment}")
        # The flag state is left alone: `fnstsw` changes no flags. A
        # following `sahf` (2 sites in Focom.exe) loads them from ah.

    elif m == 'fscale':
        lines.append(f"_st[0] *= pow(2.0, (double)(int)_st[1]); {comment}")

    elif m == 'fnsave' or m == 'fsave' or m == 'frstor':
        # The register file is ours, not a 108-byte x87 image; a save/restore
        # pair round-trips through memory we never interpret, so as long as
        # both sides are no-ops the stack is exactly where it was.
        lines.append(f"/* {m}: FPU state is not a memory image here */ {comment}")

    elif m == 'fninit' or m == 'finit':
        lines.append(f"/* finit */ {comment}")

    return lines
