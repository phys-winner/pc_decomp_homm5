"""Strict statement replay; never regenerate a function or discard hand patches.

Every instruction annotation is inventoried, including already-supported widths.
Only exact old/current lifter output (ignoring whitespace) or the exact checked
lifter trap is accepted. Plan all edits before writing; preserve original EOLs.
"""
import argparse
import collections
from concurrent.futures import ProcessPoolExecutor
import functools
import hashlib
import importlib
import json
from pathlib import Path
import re
import sys
import bisect
import capstone
import keystone
import pefile
from lift32_math_legacy import legacy_lines
from lift32_math_cache import cached, wrapped, cache_ranges, repair_helpers

ROOT=Path(__file__).resolve().parents[1]
# LF-b: the pre-repair fdivp/fdivrp zero guards. D is one lvalue, repeated.
_LFB_D=r'([A-Za-z_][\w.]*(?:\[[^\]\n;=]+\]|\([^)\n;=]*\))*)'
_LFB_LV=r'(?:[A-Za-z_][\w.]*(?:\[[^\]\n;=]+\]|\([^)\n;=]*\))*)'
_LFB_POP=r'(?:fp_pop\(\)|h5_fpu_cache_pop\(&[^)\n]*\)|\((?:[^()\n]*,\s*)+'+_LFB_LV+r'\))'
LFB_GUARD=re.compile(
    r'\{ double _v = '+_LFB_POP+r'; '+_LFB_D+r' = (?:_v == 0\.0 \? \1 : \1 / _v|\1 == 0\.0 \? _v : _v / \1); \}')
_bootstrap=argparse.ArgumentParser(add_help=False)
_bootstrap.add_argument('--vendor',type=Path)
_bootstrap.add_argument('--root',type=Path)
_boot,_=_bootstrap.parse_known_args()
if _boot.root: ROOT=_boot.root.resolve()
if _boot.vendor:
    VENDOR=_boot.vendor
elif (ROOT/'tools/pcrecomp_source.py').is_file():
    # BioShock 2 owns an overlay loader; prepare its private tools, never edit
    # the pinned dependency or import its full game-generation entry script.
    from pcrecomp_source import patched_tools
    VENDOR=Path(patched_tools()).parent
else:
    VENDOR=next((p for p in [ROOT/'reference/pcrecomp',ROOT/'tools/pcrecomp'] if (p/'tools/lift/lift32.py').is_file()),ROOT/'reference/pcrecomp')
sys.path.insert(0,str(VENDOR))
from tools.lift.lift32 import Lifter, SHADOW_ARITH
TARGET={'div','idiv','imul','fist','fistp','fisttp','fscale','fninit','finit',
        'fnstenv','fstenv','fldenv','fnsave','fsave','frstor','fnstsw','fstsw',
        'pmaxsw','punpcklwd','punpckhwd','packssdw'}
TARGET |= SHADOW_ARITH
TARGET |= {'fld','fnclex','fclex','fstp'}
ENV={'fnstenv','fstenv','fldenv','fnsave','fsave','frstor'}
COMMENT=re.compile(r'/\*\s*0[xX]([0-9A-Fa-f]{1,8})\s*:\s*([a-z0-9]+)(.*?)\s*\*/',re.S|re.I)
GAP=r'(?:\s|/\*.*?\*/)*'
TRAP=re.compile(r'void_lift_trap'+GAP+r'\('+GAP+r'0[xX]([0-9A-Fa-f]{1,8})[uUlL]*'+GAP+r','+GAP+r'"([a-zA-Z0-9]+)([^"\n]*)"'+GAP+r'\)'+GAP+r';',re.S)
TOKEN=re.compile(r'"(?:\\.|[^"\\])*"|/\*.*?\*/|//[^\n]*|[A-Za-z_]\w*|0[xX][0-9A-Fa-f]+[uUlL]*|\d+[uUlLfF]*|>>=|<<=|==|!=|<=|>=|&&|\|\||<<|>>|\+\+|--|\S',re.S)
LEFTOVER=re.compile(r'\b_dividend\s*[/%]|\b_n\s*[/%]\s*_d\b|\(\s*uint32_t\s*\)\s*\(\s*\(\s*int32_t\s*\)[^;]{0,240}\*\s*\(\s*int32_t\s*\)|\bfp_to_int\s*\(|\bfp_st0_to_i64\s*\(|pow\s*\(\s*2\.0\s*,\s*(?:\(\s*double\s*\))?\(\s*int\s*\)\s*_st\s*\[\s*1\s*\]')
LEGACY_MULT=re.compile(r'\b(?:int32_t|int64_t)\s+_r\s*=\s*[^;]*\(\s*int(?:8|16|32)_t\s*\)[^;]*\*')
# A target trap with an unknown PC/expression shape must fail closed too.
UNKNOWN_TARGET_TRAP=re.compile(r'\bvoid_lift_trap\b[^;]{0,1024}"(?:'+ '|'.join(sorted(TARGET)) +r')(?:\s|\")',re.I)
OLD_REPAIRED_HELPER=re.compile(r'\blift32_(?:divide|imul)\s*\([^;]*\bMEM(?:16|32|64)\s*\(|\blift32_fist_st0\s*\(|\bmmx_punpcklwd\s*\([^;]*\bMEM64\s*\(|\blift32_shadow_sign\s*\(\s*[01]\s*\)')
SPLICE=r'(?:\\\r?\n)*'
LEX=re.compile(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/'+SPLICE+r'\*.*?(?:\*'+SPLICE+r'/|\Z)|/'+SPLICE+r'/(?:\\\r?\n|[^\r\n])*',re.S)
NOOP=re.compile(r'/\*\s*(?:(?:fnsave|fsave|frstor)\s*:\s*FPU\s+state\s+is\s+not\s+a\s+memory\s+image\s+here|finit)\s*\*/',re.I)

def source_layout(text):
    parts=[];pos=0;annotations=[];comments=[];strings=[]
    for token in LEX.finditer(text):
        value=re.sub(r'\\\r?\n','',token[0])
        if value.startswith(('/*','//')):
            if value.startswith('/*') and not value.endswith('*/'):raise ValueError('unterminated C block comment')
            parts.extend((text[pos:token.start()],re.sub(r'[^\r\n]',' ',token[0])));pos=token.end()
            comments.append(token)
            annotation=COMMENT.fullmatch(text,token.start(),token.end())
            if annotation:annotations.append(annotation)
        else:strings.append((token.start(),token.end()))
    parts.append(text[pos:])
    return ''.join(parts),annotations,comments,strings

def executable_traps(clean,strings,regex=TRAP):
    starts=[a for a,b in strings]
    for match in regex.finditer(clean):
        i=bisect.bisect_right(starts,match.start())-1
        if i<0 or match.start()>=strings[i][1]:yield match

def reject_legacy(text,path,layout=None):
    if '\\\n' in text or '\\\r\n' in text:
        text=re.sub(r'\\\r?\n','',text);layout=None
    clean,_,comments,strings=layout or source_layout(text)
    arithmetic=clean
    if strings:
        pieces=[];pos=0
        for a,b in strings:pieces.extend((clean[pos:a],' '*(b-a)));pos=b
        pieces.append(clean[pos:]);arithmetic=''.join(pieces)
    if any(NOOP.fullmatch(t[0]) for t in comments):raise ValueError(f'{path}: legacy x87 no-op marker remains')
    if LEFTOVER.search(arithmetic) or LEGACY_MULT.search(arithmetic) or any(executable_traps(clean,strings,UNKNOWN_TARGET_TRAP)) or OLD_REPAIRED_HELPER.search(arithmetic):
        raise ValueError(f'{path}: unannotated or unknown legacy math/target trap remains')
    for call in re.finditer(r'\blift32_env\s*\(',arithmetic):
        depth=0;commas=0;closed=False
        for token in tokens(arithmetic[call.end()-1:call.end()+4096]):
            value=token[0]
            if value=='(':depth+=1
            elif value==')':
                depth-=1
                if depth==0:closed=True;break
            elif value==',' and depth==1:commas+=1
        if not closed or commas!=4:raise ValueError(f'{path}: legacy or unknown environment call requires verified bytes and guest PC')
def tokens(code):
    return [t for t in TOKEN.finditer(code) if not t[0].startswith(('/*','//'))]
@functools.lru_cache(maxsize=16384)
def pattern(code):
    return tuple(t[0] for t in tokens(code))
@functools.lru_cache(maxsize=65536)
def decode(asm,pc):
    data,_=KS.asm(asm,pc)
    ins=list(CS.disasm(bytes(data),pc))
    if len(ins)!=1: raise ValueError(f'not one instruction {pc:08X}: {asm}')
    return ins[0]
KS=keystone.Ks(keystone.KS_ARCH_X86,keystone.KS_MODE_32)
CS=capstone.Cs(capstone.CS_ARCH_X86,capstone.CS_MODE_32);CS.detail=True
@functools.lru_cache(maxsize=65536)
def codes_for(asm,pc,raw=None):
    ins=next(CS.disasm(raw,pc,count=1)) if raw else decode(asm,pc)
    if raw and ''.join((ins.mnemonic+ins.op_str).split()) != ''.join(asm.split()):
        raise ValueError(f'comment/image mismatch {pc:08X}: {asm} vs {ins.mnemonic} {ins.op_str}')
    lifter=Lifter()
    current='\n'.join(lifter.lift_instruction(ins))
    if ins.mnemonic=='fsincos':
        current=f'{{ g_st_i64[0] = 0; /* invalidate FILD shadow */ {{ double _a = _st[0]; _st[0] = sin(_a); fp_push(cos(_a)); }} _fpu_cmp = 1; /* 0x{pc:08X}: {ins.mnemonic} {ins.op_str} */ }}'
    elif ins.mnemonic in ('fprem','fprem1'):
        current=f'{{ g_st_i64[0] = 0; /* invalidate FILD shadow */ void_fpu_remainder(0x{pc:08X}u, {int(ins.mnemonic=="fprem1")}); /* 0x{pc:08X}: {ins.mnemonic} {ins.op_str} */ }}'
    # Exact first-round recognizer, with original operand addressing and memory
    # expressions. This is recognition only; never use these forms for emission.
    lifter._math_memory=False; lifter._address16=False
    round0='\n'.join(lifter._lift_instruction(ins))
    if ins.mnemonic in SHADOW_ARITH-{'fabs','fchs'}:
        round0=current[2:-2] if current.startswith('{ g_st_i64') else current
    comment=f'/* 0x{pc:08X}: {ins.mnemonic} {ins.op_str} */'
    if ins.mnemonic in {'fabs','fchs'}:
        expr='fabs(_st[0])' if ins.mnemonic=='fabs' else '-_st[0]'
        round0=f'g_st_i64[0] = 0; /* invalidate FILD shadow */ _st[0] = {expr}; {comment}'
    elif ins.mnemonic=='fld' and ins.operands[0].type==1:
        from capstone.x86 import X86_REG_ST0
        round0=f'fp_push(_st[{ins.operands[0].reg-X86_REG_ST0}]); {comment}'
    elif ins.mnemonic in ENV:
        round0=re.sub(r', 0x[0-9A-F]{8}u\);',');',round0)
    elif ins.mnemonic in {'fclex','fnclex'}:
        round0=f'/* fclex: no exception state modelled */ {comment}'
    elif ins.mnemonic in {'fist','fistp','fisttp'}:
        bits=ins.operands[0].size*8;addr=lifter._fmt_mem_addr(ins.operands[0].mem)
        pop=' (void)fp_pop();' if ins.mnemonic!='fist' else ''
        round0=f'{{ uint64_t _q = lift32_fist_st0(_st[0], g_st_i64[0], {bits}, _fpu_cw, {int(ins.mnemonic=="fisttp")}); MEM{bits}({addr}) = (uint{bits}_t)_q;{pop} }} {comment}'
    elif ins.mnemonic=='punpcklwd' and ins.operands[0].size==8:
        round0=f'{lifter._mm_write(ins.operands[0], "mmx_punpcklwd("+lifter._mm_read(ins.operands[0])+", "+lifter._mm_read(ins.operands[1])+")")}; {comment}'
    old='\n'.join(legacy_lines(lifter,ins))
    # SSE/MMX forms that were supported already retain their exact output.
    if not old and ins.mnemonic in {'pmaxsw','punpcklwd','punpckhwd','packssdw'}: old=current
    trap=f'void_lift_trap(0x{ins.address:08X}u, {json.dumps(ins.mnemonic+" "+ins.op_str)});'
    previous=[round0]
    if ins.mnemonic in {'faddp','fsubp','fsubrp','fmulp','fdivp','fdivrp','fpatan','fyl2x','fyl2xp1'} and current.startswith('{ g_st_i64'):
        prefix=current.split('/* invalidate FILD shadow */',1)[0]
        if 'g_st_i64[0]' not in prefix:
            prior=current.replace('{ g_st_i64','{ g_st_i64[0] = 0; g_st_i64',1)
            previous.extend((prior,prior[2:-2]))
    if ins.mnemonic in {'faddp','fsubp','fsubrp','fmulp','fdivp','fdivrp'} and ins.operands and ins.operands[0].reg==capstone.x86.X86_REG_ST0:
        bodies={'faddp':'_st[0] += _v;', 'fsubp':'_st[0] -= _v;', 'fsubrp':'_st[0] = _v - _st[0];', 'fmulp':'_st[0] *= _v;', 'fdivp':'_st[0] = _v == 0.0 ? _st[0] : _st[0] / _v;', 'fdivrp':'_st[0] = _st[0] == 0.0 ? _v : _v / _st[0];'}
        body='{ double _v = fp_pop(); '+bodies[ins.mnemonic]+' } '+comment
        previous += [body, '{ g_st_i64[1] = 0; /* invalidate FILD shadow */ '+body+' }', '{ g_st_i64[0] = 0; g_st_i64[1] = 0; /* invalidate FILD shadow */ '+body+' }']
    if ins.mnemonic in ('fdivp','fdivrp') and ins.operands and ins.operands[0].reg!=capstone.x86.X86_REG_ST0:
        # Pre-LF-b emission. The lifter now divides directly; --check rewrites this shape.
        i=ins.operands[0].reg-capstone.x86.X86_REG_ST0
        d=f'_st[{i-1}]'
        if ins.mnemonic=='fdivp':
            guarded=f'{{ double _v = fp_pop(); {d} = _v == 0.0 ? {d} : {d} / _v; }} {comment}'
        else:
            guarded=f'{{ double _v = fp_pop(); {d} = {d} == 0.0 ? _v : _v / {d}; }} {comment}'
        previous += [guarded, '{ g_st_i64['+str(i)+'] = 0; /* invalidate FILD shadow */ '+guarded+' }']
    if ins.mnemonic=='fstp' and ins.operands[0].type==1:
        previous.append(re.sub(r'fp_occupy\([0-7]\); ','',current))
    if ins.mnemonic in {'fnstsw','fstsw'} and ins.operands and ins.operands[0].type==3:
        previous.append(f'MEM16({lifter._fmt_mem_addr(ins.operands[0].mem)}) = lift32_status(); {comment}')
    if ins.mnemonic in {'pmaxsw','punpckhwd','packssdw'} and ins.operands[0].size==8:
        from tools.lift.lift32 import MMX_BINOPS
        expr=MMX_BINOPS[ins.mnemonic].format(a=lifter._mm_read(ins.operands[0]),b=lifter._mm_read(ins.operands[1]))
        previous.append(f'{lifter._mm_write(ins.operands[0],expr)}; {comment}')
    if ins.mnemonic in {'fabs','fchs'}:
        previous.append(current.replace('lift32_shadow_sign(&g_st_i64[0], ','lift32_shadow_sign('))
    if '/* invalidate FILD shadow */ ' in round0:
        previous.append(round0.split('/* invalidate FILD shadow */ ',1)[1])
    if ins.mnemonic in ('fist','fistp','fisttp'):
        previous.append(round0.replace('lift32_fist_st0(_st[0], g_st_i64[0],','lift32_fist(_st[0],'))
    return current,[v for v in (old,trap,*previous) if v]
@functools.lru_cache(maxsize=32)
def image_for(directory):
    directory=Path(directory);rp=directory/'report.json'
    if not rp.is_file():return None
    report=json.loads(rp.read_text())
    names={'game':'Game.exe','gamemodule':'GameModule.dll','engine':'Engine.dll','fs':'FS.dll','vfs':'VFS.dll','sound':'Sound.dll','video':'Video.dll','renderer':'RendererD3D.dll','nxcharacter':'NxCharacter.dll','physxcore':'PhysXCore.dll','physxcooking':'PhysXCooking.dll','d3dxcompiler':'d3dx9_36.dll'}
    path=ROOT/report['input_image'] if 'input_image' in report else directory.parent/'input'/names[directory.name.removesuffix('-x86')]
    data=path.read_bytes();expected=report.get('rebased_sha256') or report.get('binary_sha256')
    if expected and hashlib.sha256(data).hexdigest()!=expected:raise ValueError(f'image drift: {path}')
    return pefile.PE(data=data,fast_load=True)
def instruction_bytes(path,pc):
    image=image_for(str(Path(path).resolve().parent))
    return image.get_data(pc-image.OPTIONAL_HEADER.ImageBase,15) if image else None

@functools.lru_cache(maxsize=256)
def condition_forms(mnemonic):
    lifter=Lifter();generic=lifter._make_condition(mnemonic);forms={pattern(generic)}
    for setter in ('cmp','test','and','or','xor','sub','dec','add','inc','bt','eflags','shl','shr','sar'):
        for width in (8,16,32):
            lifter._flag_state=(setter,'_flag_a, _flag_b');lifter._flag_width=width
            forms.add(pattern(lifter._make_condition(mnemonic)))
    # CheckedLifter's MSVC-safe sign predicates.
    value='((uint32_t)(_flag_a) & (uint32_t)(_flag_b))';sign=f'({value} & 0x80000000u)'
    for c in (f'({sign} != 0u)',f'({sign} == 0u)',f'({value} != 0u && {sign} == 0u)',f'({value} == 0u || {sign} != 0u)'):
        forms.add(pattern(c))
    return generic,forms

def _flag_writer(ins):
    import capstone.x86 as x
    # Capstone shares the EFLAGS/FPSW metadata union. Ordinary x87 status
    # changes do not replace integer flags; only FCOMI/FUCOMI do so.
    if ins.mnemonic.startswith('f'):
        return ins.mnemonic in {'fcomi','fcomip','fucomi','fucomip'}
    if ins.mnemonic in {'shl','sal','shr','sar','shld','shrd','rol','ror','rcl','rcr'} and ins.operands and ins.operands[-1].type==x.X86_OP_IMM:
        count=ins.operands[-1].imm&31
        if ins.mnemonic in {'rol','ror'}:count%=ins.operands[0].size*8
        elif ins.mnemonic in {'rcl','rcr'} and ins.operands[0].size<4:count%=ins.operands[0].size*8+1
        if not count:return False
    mask=0
    for name in dir(x):
        if name.startswith(('X86_EFLAGS_MODIFY_','X86_EFLAGS_RESET_','X86_EFLAGS_SET_','X86_EFLAGS_UNDEFINED_')) and name.rsplit('_',1)[-1] in {'CF','PF','AF','ZF','SF','OF'}:
            mask |= getattr(x,name)
    return bool(ins.eflags & mask)

@functools.lru_cache(maxsize=4096)
def consumer_templates(asm,pc,raw):
    decoded=next(CS.disasm(raw,pc)) if raw else decode(asm,pc)
    class InstructionView:
        def __getattr__(self,name):return getattr(decoded,name)
        def get_branch_target(self):
            from capstone.x86 import X86_OP_IMM
            return decoded.operands[0].imm if decoded.operands and decoded.operands[0].type==X86_OP_IMM else None
    ins=InstructionView()
    fresh=Lifter(precise_sbb=True,precise_carry=True)
    current='\n'.join(fresh.lift_instruction(ins));known=[current]
    for setter in ('cmp','test','and','or','xor','sub','dec','add','inc','bt','eflags','shl','shr','sar'):
        for width in (8,16,32):
            for precise in (False,True):
                lifter=Lifter(precise_sbb=precise,precise_carry=precise)
                lifter._flag_state=(setter,'_flag_a, _flag_b');lifter._flag_width=width
                known.append('\n'.join(lifter.lift_instruction(ins)))
    # The checked wrapper replaces signed TEST predicates for MSVC.
    value='((uint32_t)(_flag_a) & (uint32_t)(_flag_b))';sign=f'({value} & 0x80000000u)'
    replacements={'TEST_S(_flag_a, _flag_b)':f'({sign} != 0u)',
                  'TEST_NS(_flag_a, _flag_b)':f'({sign} == 0u)',
                  'TEST_G(_flag_a, _flag_b)':f'({value} != 0u && {sign} == 0u)',
                  'TEST_LE(_flag_a, _flag_b)':f'({value} == 0u || {sign} != 0u)'}
    for code in list(known):
        for old,new in replacements.items():
            if old in code:known.append(code.replace(old,new))
    # Generation may add its standard backward-edge hook around a goto.
    expanded=[]
    for code in known:
        expanded.extend([code,re.sub(r'goto (L_[0-9A-F]+);',r'{ RECOMP_BACKEDGE(); goto \1; }',code)])
    return current,tuple(dict.fromkeys(expanded))

def repair_imul_consumers(text,path,verified_bytes=None,layout=None):
    clean,annotations,_,_=layout or source_layout(text)
    taint=False;last=0;edits=[];writer_cache={}
    for m in annotations:
        between=clean[last:m.start()]
        if re.search(r'\bvoid\s+sub_\w+\s*\(',between):taint=False
        last=m.end();mn=m[2].lower();pc=int(m[1],16)
        asm=' '.join((m[2]+m[3]).split()).lower()
        if mn=='imul':taint=True;continue
        if not taint:continue
        consumer=mn in ('sbb','loope','loopne','loopz','loopnz') or mn.startswith(('set','cmov')) or mn.startswith('j') and mn not in ('jmp','jecxz','jcxz')
        if consumer:
            raw=verified_bytes.get(pc) if verified_bytes is not None else instruction_bytes(path,pc) if Path(path).exists() else None
            current,known=consumer_templates(asm,pc,bytes(next(CS.disasm(raw,pc)).bytes) if raw else None)
            start=text.rfind('\n',0,m.start())+1
            window=clean[start:m.end()+2000];ts=tokens(window);vals=tuple(t[0] for t in ts)
            matched=None
            for code in known:
                expected=pattern(code)
                if vals[:len(expected)]!=expected:continue
                end=start+ts[len(expected)-1].end()
                if end<=m.start() and not tokens(clean[end:m.start()]):end=m.end()
                eol=text.find('\n',end)
                if eol<0:eol=len(text)
                if end<m.end() or tokens(clean[end:eol]):continue
                matched=(code,end);break
            if matched is None:raise ValueError(f'{path}:{m[1]}: unrecognized complete IMUL consumer statement')
            code,end=matched
            if pattern(code)!=pattern(current):
                # Preserve the generator's verified backedge wrapper.
                if 'RECOMP_BACKEDGE' in code:current=re.sub(r'goto (L_[0-9A-F]+);',r'{ RECOMP_BACKEDGE(); goto \1; }',current)
                indent=re.match(r'[ \t]*',text[start:]).group()
                first=start+ts[0].start()
                if pattern(code)!=pattern(current):
                    edits.append((first,end,current.replace('\n',('\r\n' if '\r\n' in text else '\n')+indent)))
            if mn=='sbb':taint=False
            continue
        # Query actual x86 flag writes rather than an incomplete opcode list.
        key=' '.join(asm.split()[:2]) if mn in {'rep','repe','repne'} else asm if mn in {'shl','sal','shr','sar','shld','shrd','rol','ror','rcl','rcr'} else mn
        if key not in writer_cache:
            raw=verified_bytes.get(pc) if verified_bytes is not None else instruction_bytes(path,pc) if Path(path).exists() else None
            ins=next(CS.disasm(raw,pc)) if raw else decode(asm,pc)
            writer_cache[key]=_flag_writer(ins)
        if writer_cache[key]:taint=False
    for a,b,v in reversed(edits):text=text[:a]+v+text[b:]
    return text,len(edits)

def rewrite(text,path,verified_bytes=None,pending_counts=None):
    eol='\r\n' if '\r\n' in text else '\n'
    layout=source_layout(text);clean,annotations,_,strings=layout
    cache_scopes=cache_ranges(clean,tokens) if "h5_fpu_cache _h5_fp;" in text else []
    matches=sorted([m for m in [*annotations,*executable_traps(clean,strings)] if m[2].lower() in TARGET],key=lambda m:m.start())
    edits=[];counts=collections.Counter();occupied=-1
    for m in matches:
        if m.start()<occupied: continue
        pc=int(m[1],16);asm=' '.join((m[2]+m[3]).split()).lower()
        raw=verified_bytes.get(pc) if verified_bytes is not None else instruction_bytes(path,pc) if Path(path).exists() else None
        if m[2].lower() in ENV and not raw: raise ValueError(f'{path}:{pc:08X}: environment instruction requires verified image bytes')
        ins=next(CS.disasm(raw,pc,count=1)) if raw else decode(asm,pc)
        current,olds=codes_for(asm,pc,bytes(ins.bytes) if raw else None)
        if any(a<=m.start()<b for a,b in cache_scopes) and ins.mnemonic.startswith('f'):
            # fpu_cache hybrid: stack-only ops run on the private copy, depth-view ops spill.
            from fpu_cache import _DEPTH_VIEW_OP
            olds=[cached(code) for code in olds]
            if _DEPTH_VIEW_OP.search(current):
                current=wrapped(current)
            else:
                olds.append(wrapped(current));current=cached(current)
        # A lowering is bounded to its own nearby statement, never a function.
        start=text.rfind('\n',0,m.start())+1
        window=text[start:m.end()+1500]
        found=None
        spans=tokens(clean[start:m.end()+1500]);actual=tuple(t[0] for t in spans)
        for is_current,code in [(True,current)]+[(False,v) for v in olds]:
            expected=pattern(code);n=len(expected)
            if not n:
                # The old FNCLEX body consists only of its exact comments.
                hit=window.find(code)
                if hit>=0:found=(False,start+hit,start+hit+len(code));break
                continue
            for k,t in enumerate(actual):
                if t==expected[0] and actual[k:k+n]==expected:
                    a=start+spans[k].start();b=start+spans[k+n-1].end()
                    if b<=m.start() and not tokens(text[b:m.start()]):b=m.end()
                    endline=text.find('\n',b)
                    if endline<0:endline=len(text)
                    suffix=COMMENT.fullmatch(text[b:endline].strip())
                    if suffix and int(suffix[1],16)==pc and ' '.join((suffix[2]+suffix[3]).split()).lower()==asm:
                        b=endline-int(endline>0 and text[endline-1]=="\r")
                    if (a<=m.start() and b>=m.end() and not text[start:a].strip()
                            and not text[b:endline].strip()):found=(is_current,a,b);break
            if found:break
        if found is None: raise ValueError(f'{path}:{text.count(chr(10),0,m.start())+1}: unknown {pc:08X} {asm}')
        same,a,b=found;occupied=b;counts[ins.mnemonic]+=1
        if not same:
            if pending_counts is not None:pending_counts[ins.mnemonic]+=1
            indent=re.compile(r'[ \t]*').match(text,start).group()
            edits.append((a,b,current.replace('\n',eol+indent)))
    parts=[];pos=0
    for a,b,v in edits: parts.extend((text[pos:a],v));pos=b
    parts.append(text[pos:])
    result=''.join(parts)
    result,helper_edits=repair_helpers(result)
    if helper_edits:
        counts['cache_helpers']+=helper_edits
        if pending_counts is not None:pending_counts['cache_helpers']+=helper_edits
    final_layout=source_layout(result) if edits or helper_edits else layout
    reject_legacy(result,path,final_layout)
    result,consumer_count=repair_imul_consumers(result,path,verified_bytes,final_layout)
    if consumer_count:
        counts['imul_flag_consumer']+=consumer_count
        if pending_counts is not None:pending_counts['imul_flag_consumer']+=consumer_count
    return result,counts,len(edits)+consumer_count+helper_edits
def plan_file(path):
    data=path.read_bytes()
    if b'void_lift_trap' not in data and not re.search(rb'/\*\s*0[xX]',data):
        reject_legacy(data.decode('utf-8'),path)
        return path,None,{},0,None
    pending=collections.Counter()
    new,counts,n=rewrite(data.decode('utf-8'),path,pending_counts=pending)
    output=new.encode('utf-8') if n else None
    hashes={'pending_sites':dict(pending),'before_sha256':hashlib.sha256(data).hexdigest(),'after_sha256':hashlib.sha256(output or data).hexdigest()}
    return path,output,counts,n,hashes
def audit_build_trees():
    # build_android.py regenerates these transformed compile inputs from the
    # canonical sources (including the deliberately hand-optimized functions).
    # Audit their repaired instructions without undoing those transformations.
    required={'div':'lift32_divide','idiv':'lift32_divide','imul':'lift32_imul',
              'fist':'lift32_fist_status','fistp':'lift32_fist_status','fisttp':'lift32_fist_status',
              'fscale':'lift32_fscale','fnstsw':'lift32_status','fstsw':'lift32_status',
              'fnstenv':'lift32_env','fstenv':'lift32_env','fldenv':'lift32_env',
              'fnsave':'lift32_env','fsave':'lift32_env','frstor':'lift32_env',
              'fninit':'lift32_fninit','finit':'lift32_fninit'}
    counts=collections.Counter();errors=[]
    for tree in [ROOT/'build'/name/'patched' for name in ('arm64','arm64-thinlto','arm64-vanilla','arm64-vanilla-thinlto','arm64-hof','arm64-hof-thinlto','arm64-common-thinlto')]:
        for path in tree.rglob('*.c'):
            text=path.read_text(encoding='utf-8')
            for m in COMMENT.finditer(text):
                mnemonic=m[2]
                line=text[text.rfind('\n',0,m.start())+1:m.start()]
                if mnemonic in {'faddp','fsubp','fsubrp','fmulp','fdivp','fdivrp'} and m[3].strip()=='st(0)':
                    counts['selfpop']+=1
                    if '_st[0] = _r; (void)fp_pop();' not in line:errors.append(f'{path}:{m[1]}: old self-pop {mnemonic}')
                if mnemonic in {'fdivp','fdivrp'} and LFB_GUARD.search(line):
                    errors.append(f'{path}:{m[1]}: LF-b guarded {mnemonic}')
                if mnemonic not in required:continue
                counts[mnemonic]+=1
                if required[mnemonic] not in line:errors.append(f'{path}:{m[1]}: old {mnemonic}')
            for m in TRAP.finditer(text):
                if m[2] in TARGET:errors.append(f'{path}:{m[1]}: old trap {m[2]}')
    return dict(counts),errors
def main():
    p=argparse.ArgumentParser();p.add_argument('--check',action='store_true');p.add_argument('--pending-build',action='store_true',help='check canonical source while explicitly marking transformed compile inputs as pending rebuild');p.add_argument('--manifest',type=Path);p.add_argument('--tree',type=Path,action='append');p.add_argument('--jobs',type=int,default=4);p.add_argument('--vendor',type=Path);p.add_argument('--root',type=Path);a=p.parse_args()
    if a.root and not a.check:p.error('--root is allowed only with --check')
    trees=[p.resolve() for p in (a.tree or [ROOT/'generated'])]
    plans=[];totals=collections.Counter();inventory=[];lfb_left=[]
    paths=sorted({p for tree in trees for p in ([tree] if tree.is_file() else tree.rglob('*')) if p.suffix.lower() in {'.c','.h','.inc','.cpp'}})
    with ProcessPoolExecutor(max_workers=a.jobs) as pool:
        for path,output,counts,n,hashes in pool.map(plan_file,paths):
            totals.update(counts)
            if counts:inventory.append({'path':str(path.relative_to(ROOT)),'sites':dict(counts),'edits':n,**hashes})
            if n: plans.append((path,output))
            if counts: print(f'{path.relative_to(ROOT)}: {sum(counts.values())} sites, {n} edits',flush=True)
            checked=(output if output is not None else path.read_bytes()).decode('utf-8')
            if LFB_GUARD.search(checked): lfb_left.append(str(path))
    build_sites,build_errors=audit_build_trees() if a.check and not a.tree and not a.pending_build else ({},[])
    if lfb_left: build_errors=list(build_errors)+[f'LF-b guard remains: {p}' for p in lfb_left]
    pending_sites=collections.Counter();pending_files=collections.Counter()
    for entry in inventory:
        pending_sites.update(entry['pending_sites']);pending_files.update(entry['pending_sites'].keys())
    report={'pending_sites':dict(pending_sites),'pending_files_per_form':dict(pending_files),'sites':dict(totals),'files_pending':len(plans),'edits':sum(x['edits'] for x in inventory),'build_sites':build_sites,'build_errors':build_errors,'build_pending':a.pending_build,'inventory':inventory}
    if a.manifest:a.manifest.write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps({k:v for k,v in report.items() if k!='inventory'}))
    if a.check:return int(bool(plans or build_errors))
    for path,data in plans:path.write_bytes(data)
    return 0
if __name__=='__main__':raise SystemExit(main())
