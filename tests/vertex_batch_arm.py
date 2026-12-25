"""The vertex kernels as compiled for ARM64, in an emulator (Unicorn): differential runs against the edition's
production bodies, broken variants, and executed instructions per vertex. No device.

    python -X utf8 tests/vertex_batch_arm.py toe cases=100000 [first=K]     one line per kernel, exit code 1 on a difference
    python -X utf8 tests/vertex_batch_arm.py toe cases=N recorded=FILE      on mesh data from the running game (run_recorded)
    python -X utf8 tests/vertex_batch_arm.py toe count [source=OLD.c] [recorded=FILE]   instructions per vertex, new (and OLD) source
    python -X utf8 tests/vertex_batch_arm.py toe mutants                    every broken variant must differ
"""
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_BLOCK
from unicorn.arm64_const import *

from test_static_tls import ROOT
from test_vertex_native import SOURCE, VertexNativeTest

sys.path.insert(0, str(ROOT / "tools"))
from android_tools import CLANG

GUEST, BASE, STACK, STOP = 0x2000000000, 0x10000000, 0x70000000, 0x7F000000
KERNELS = ("point", "curve", "blend", "light")
# What the cases of each kernel use of the guest's low 2 MiB (512-byte steps); anything else stays 0xCD and is checked
# by the full-memory cases of test_vertex_native.py.
STACK_WINDOW, LOW = (0x7FE00, 0x400), (0, 0x200)
WINDOWS = (
    (LOW, (0x10000, 0x400), (0x20000, 0x800), (0x30000, 0x400), STACK_WINDOW),
    (LOW, (0x11000, 0x200), (0x40000, 0x400), (0x4FE00, 0x800), STACK_WINDOW),
    (LOW, (0x12000, 0x200), (0x60000, 0x4200), (0x70000, 0x600), (0x71000, 0x600), (0x74000, 0x800), STACK_WINDOW),
    (LOW, (0x13000, 0x200), (0x14000, 0x200), (0x90000, 0x400), (0xA0000, 0x400), (0xA8000, 0x400), (0x1C0000, 0x10200), STACK_WINDOW))

LIBC = r'''
#define FREE __attribute__((visibility("hidden"),no_builtin("memcpy","memset","memmove","memcmp")))
FREE void *memcpy(void *d,const void *s,size_t n){uint8_t *a=d;const uint8_t *b=s;while(n>=16){__builtin_memcpy_inline(a,b,16);a+=16;b+=16;n-=16;}while(n--)*a++=*b++;return d;}
FREE void *memmove(void *d,const void *s,size_t n){uint8_t *a=d;const uint8_t *b=s;if(a<=b)while(n--)*a++=*b++;else while(n--)a[n]=b[n];return d;}
FREE void *memset(void *d,int c,size_t n){uint8_t *a=d;uint64_t v=0x0101010101010101ull*(uint8_t)c;while(n>=8){__builtin_memcpy_inline(a,&v,8);a+=8;n-=8;}while(n--)*a++=(uint8_t)c;return d;}
FREE int memcmp(const void *x,const void *y,size_t n){const uint8_t *a=x,*b=y;while(n>=8){uint64_t p,q;__builtin_memcpy_inline(&p,a,8);__builtin_memcpy_inline(&q,b,8);if(p!=q)return 1;a+=8;b+=8;n-=8;}while(n--)if(*a++!=*b++)return 1;return 0;}
'''


def build(edition, label, source, count=False):
    VertexNativeTest.setUpClass()
    test = VertexNativeTest()
    out = test.probe(edition, "arm-" + edition + "-" + label, source=source, arch="arm64")
    probe = (out / "probe.c").read_text()
    if count:                                        # as shipped: no trace ring
        probe = probe.replace("#define RECOMP_TRACE", "")
    probe = probe[:probe.index("static double seconds(void)")]

    def sub(old, new):
        nonlocal probe
        assert probe.count(old) == 1, old
        probe = probe.replace(old, new)
    sub("uint8_t memory[MEMORY_BYTES];", "#define RECOMP_ENTER_SIZE 128")
    sub("#define VOID_GUEST_BASE ((uintptr_t)memory)", "#define VOID_GUEST_BASE 0x%Xull" % GUEST)
    sub('#include "recomp_types.h"', '#include "recomp_types.h"\n#define memory (*(uint8_t (*)[MEMORY_BYTES])0x%Xull)' % GUEST)
    probe = probe.replace("uintptr_t memory, unsigned bytes", "uintptr_t guest_address, unsigned bytes").replace("(void)memory;", "(void)guest_address;")
    flat = [w for group in WINDOWS for w in group]
    starts = [sum(len(g) for g in WINDOWS[:k]) for k in range(5)]
    text = "static const uint32_t windows[][2]={" + ",".join("{0x%Xu,0x%Xu}" % w for w in flat) + "};\n"
    text += "static const uint8_t window_first[]={" + ",".join(map(str, starts)) + "};static unsigned window_kernel;\n"
    text += "#define EACH_WINDOW(w) for(unsigned w=window_first[window_kernel];w<window_first[window_kernel+1];w++)\n"
    sub("static uint64_t fnv(", text + "static uint64_t fnv(")
    sub("{uint64_t h=fnv(memory,LOW_BYTES);memcpy(s.memory_digest,&h,8);}",
        "{uint64_t h=1469598103934665603ull;EACH_WINDOW(w)for(uint32_t i=0;i<windows[w][1];i+=8){h^=MEM64(windows[w][0]+i);h*=1099511628211ull;}memcpy(s.memory_digest,&h,8);}")
    start = probe.index("static const uint32_t region_start[]")
    stop = probe.index("\n", probe.index("static void load_regions("))
    probe = probe[:start] + """enum {SAVED_BYTES=0x20000};static size_t saved_bytes;
#define TABLES (window_kernel==0?(at+=region(to,at,POINT_MIN,4,save),at+=region(to,at,POINT_SCALE,4,save)):window_kernel==1?(at+=region(to,at,CURVE_TABLE,0x8000,save)):0)
static size_t region(uint8_t *to,size_t at,uint32_t va,size_t n,int save){if(save)memcpy(to+at,memory+va,n);else memcpy(memory+va,to+at,n);return n;}
static void regions(uint8_t *to,int save){size_t at=0;EACH_WINDOW(w)at+=region(to,at,windows[w][0],windows[w][1],save);TABLES;saved_bytes=at;}
static void save_regions(uint8_t *to){regions(to,1);}
static void load_regions(const uint8_t *from){regions((uint8_t*)from,0);}""" + probe[stop:]
    probe = probe.replace("memcmp(oracle_memory,actual_memory,sizeof actual_memory)", "memcmp(oracle_memory,actual_memory,saved_bytes)")
    sub("memset(memory,0xCD,LOW_BYTES);", "EACH_WINDOW(w)memset(memory+windows[w][0],0xCD,windows[w][1]);")
    sub("for(uint32_t i=0;i<0x4000;i+=4)MEM32(0x1E0000+i)=rnd();", "")
    sub("for(unsigned i=0;i<0x8000;i+=4)MEM32(CURVE_TABLE+i)=rnd();", "if(alias>=5||!MEM32(CURVE_TABLE+0x7FFC))for(unsigned i=0;i<0x8000;i+=4)MEM32(CURVE_TABLE+i)=rnd()|1u;")
    probe += r'''
typedef struct {void (*setup)(uint32_t,unsigned);void (*original)(void);void (*native)(void);const char *name;unsigned aliases;} kernel;
#define KERNEL(k) kernel one=k==0?(kernel){setup_point,POINT_ENTRY,void_vertex_point,"point",9}:k==1?(kernel){setup_curve,CURVE_ENTRY,void_vertex_curve,"curve",10}: \
    k==2?(kernel){setup_blend,BLEND_ENTRY,void_vertex_blend,"blend",8}:(kernel){setup_light,LIGHT_ENTRY,void_vertex_light,"light",9}
/* cases [first, first + count): the number of the first difference + 1, or 0; *runs = how many took the kernel */
__attribute__((visibility("default"))) uint32_t arm_many(unsigned k,uint32_t first,uint32_t count,uint32_t *runs) {
    KERNEL(k);window_kernel=k;
    for(uint32_t i=first;i<first+count;i++){
        oracle_calls=0;case_number=(int)i;
        if(compare(one.setup,one.original,one.native,i*0x9E3779B9u+17u+k,i%one.aliases,one.name))return i+1u;
        *runs+=oracle_calls==1;
    }
    return 0;
}
/* Recorded streams of the game (a private file, see run_recorded): each case takes its vertices from a random place of them. */
static const uint8_t *recorded;
static const uint8_t *recorded_at(unsigned array,uint32_t n) {
    static const uint32_t size[]={24,20,64,12};const uint32_t *counts=(const uint32_t*)recorded+1;
    const uint8_t *p=recorded+32+0x8000;for(unsigned i=0;i<array;i++)p+=size[i]*(size_t)counts[i];
    return p+size[array]*(size_t)(rnd()%(counts[array]-n+1u));
}
static void recorded_direction(uint32_t to) {         /* a unit vector * 16384, as 00CF88F0 packs it */
    const uint8_t *v=recorded_at(1,1)+8;for(unsigned i=0;i<3;i++)MEM16(to+2*i)=(uint16_t)(int16_t)(((int)v[i]*2-255)*16384/255);MEM16(to+6)=0;
}
static void recorded_setup(uint32_t seed,unsigned k) {
    static void (*const setups[])(uint32_t,unsigned)={setup_point,setup_curve,setup_blend,setup_light};
    setups[k](seed,0);
    if(k==0){
        memcpy(memory+NORMALS,recorded_at(1,64),64*20);recorded_direction(DIR);
        for(unsigned i=0;i<3;i++)MEMF(COLOR+4*i)=(float)(rnd()%2001u)/1000.0f;
        memcpy(memory+POINT_MIN,recorded+20,4);memcpy(memory+POINT_SCALE,recorded+24,4);
        if(rnd()&1)for(unsigned i=0;i<256;i++)MEM16(ACC+2*i)=(uint16_t)(rnd()%6000u);
    } else if(k==1){
        memcpy(memory+CURVE_TABLE,recorded+32,0x8000);
        for(unsigned i=0;i<256;i++)MEM16(CURVE_ACC+2*i)=(uint16_t)(rnd()%((rnd()&7)?9000u:32768u));
    } else if(k==2){
        for(unsigned i=0;i<8;i++)memcpy(memory+MATRICES+0x800*i,recorded_at(2,32),0x800);memcpy(memory+POSITIONS,recorded_at(3,64),64*12);
        memcpy(memory+WEIGHTS,recorded_at(0,64),64*24);
    } else {
        const uint8_t *v=recorded_at(1,64);for(unsigned i=0;i<64;i++)memcpy(memory+LIGHT_NORMALS+4*i,v+20*i+8,4);
        recorded_direction(LIGHT);
    }
}
__attribute__((visibility("default"))) uint32_t arm_recorded(const uint8_t *file,unsigned k,uint32_t first,uint32_t count,uint32_t *runs) {
    KERNEL(k);window_kernel=k;recorded=file;
    for(uint32_t i=first;i<first+count;i++){
        oracle_calls=0;case_number=(int)i;
        if(compare(recorded_setup,one.original,one.native,i*0x9E3779B9u+17u+k,k,one.name))return i+1u;
        *runs+=oracle_calls==1;
    }
    return 0;
}
__attribute__((visibility("default"))) void arm_setup(unsigned k,uint32_t seed,unsigned vertices) {
    KERNEL(k);window_kernel=k;bench_n=vertices;benchmarking=1;one.setup(seed,0);recomp_yield_hook=NULL;g_backedges=0;callee_policy=0;
}
__attribute__((visibility("default"))) void arm_recorded_setup(const uint8_t *file,unsigned k,uint32_t seed,unsigned vertices) {
    window_kernel=k;recorded=file;bench_n=vertices;benchmarking=1;recorded_setup(seed,k);recomp_yield_hook=NULL;g_backedges=0;callee_policy=0;
}
__attribute__((visibility("default"))) void arm_run(unsigned k){KERNEL(k);one.native();}
#include "native.c"
'''
    text = "#include <stddef.h>\n#include <stdint.h>\n" + LIBC + probe
    text = text.replace("fprintf(stderr,", "(void)((void*)0,").replace("printf(", "(void)(")
    (out / "arm.c").write_text(text, encoding="utf-8")
    (out / "host.h").write_text('#include "recomp_types.h"\n', encoding="utf-8")
    # native_mode.h without files: the kernels.
    (out / "native_mode.h").write_text("#ifndef VOID_NATIVE_MODE_H\n#define VOID_NATIVE_MODE_H\ntypedef int void_native_mode_cache;\n"
        "#define VOID_NATIVE_MODE_CACHE_INIT (-1)\nstatic inline int void_native_mode_get(void_native_mode_cache *c,const char *f,const char *l)"
        "{(void)c;(void)f;(void)l;return 0;}\n#endif\n", encoding="utf-8")
    command = [str(CLANG), "--target=aarch64-linux-android29", "-O2", "-std=gnu11", "-w", "-fPIC", "-fvisibility=hidden", "-fno-stack-protector",
               "-fno-strict-aliasing", "-fwrapv", "-ffp-contract=off", "-fno-math-errno", "-nostdlib", "-shared", "-Wl,-Bsymbolic",
               "-Wl,--unresolved-symbols=ignore-all", "-Wl,--pack-dyn-relocs=none", "arm.c", "-o", "arm.so"]
    done = subprocess.run(command, cwd=out, capture_output=True, text=True, creationflags=subprocess.CREATE_NO_WINDOW)
    if done.returncode:
        raise RuntimeError(done.stderr[-4000:])
    return out / "arm.so"


class Machine:
    def __init__(self, path):
        self.uc = uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.symbols = {}
        mapped = set()

        def need(start, size, rights=3):               # data without the execute right: stores are 100 times faster
            pages = [p for p in range(start & ~4095, (start + size + 4095) & ~4095, 4096) if p not in mapped]
            while pages:                              # whole runs: a mapping per page is slow
                run = 1
                while run < len(pages) and pages[run] == pages[0] + 4096 * run:
                    run += 1
                uc.mem_map(pages[0], 4096 * run, rights)
                mapped.update(pages[:run])
                pages = pages[run:]
        self.need = need
        with open(path, "rb") as f:
            elf = ELFFile(f)
            for seg in elf.iter_segments():
                if seg["p_type"] == "PT_LOAD":
                    need(BASE + seg["p_vaddr"], seg["p_memsz"], 5 if seg["p_flags"] & 1 else 3)
                    uc.mem_write(BASE + seg["p_vaddr"], seg.data())
            table = elf.get_section_by_name(".symtab")
            for s in table.iter_symbols():
                if s["st_shndx"] != "SHN_UNDEF":
                    self.symbols[s.name] = (BASE + s["st_value"], s["st_size"])
            for sec in elf.iter_sections():
                if sec["sh_type"] == "SHT_RELA":
                    for rel in sec.iter_relocations():
                        if rel["r_info_type"] != 1027:
                            continue                  # a file or exit call of the routers, never reached here
                        uc.mem_write(BASE + rel["r_offset"], (BASE + rel["r_addend"]).to_bytes(8, "little"))
        need(STACK, 0x400000)
        uc.mem_map(STOP, 4096, 5)
        uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)

    def call(self, name, *args):
        uc = self.uc
        uc.reg_write(UC_ARM64_REG_SP, STACK + 0x3F0000)
        uc.reg_write(UC_ARM64_REG_LR, STOP)
        uc.reg_write(UC_ARM64_REG_FPCR, 0)
        for i, v in enumerate(args):
            uc.reg_write(UC_ARM64_REG_X0 + i, v)
        uc.emu_start(self.symbols[name][0], STOP)
        return uc.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF


def machine(path, out):
    m = Machine(path)
    m.need(GUEST, 0x1000)
    m.need(GUEST + 0x10000, 0xA0000)
    m.need(GUEST + 0x1C0000, 0x31000)
    names = (Path(out) / "names.h").read_text()
    for define, size in (("POINT_MIN", 4), ("POINT_SCALE", 4), ("CURVE_TABLE", 0x8000)):
        m.need(GUEST + (int(re.search("#define " + define + r" 0x([0-9A-F]+)", names)[1], 16) & ~4095), size + 4096)
    return m


def run(edition, label, source, cases, first=0, kernels=range(4), quiet=False):
    path = build(edition, label, source)
    bad = []
    for k in kernels:
        taken = at = 0
        for start in range(first, first + cases, 1000):
            if (start - first) % 4000 == 0:           # a fresh emulator now and then: its code buffer
                m = machine(path, path.parent)
                m.uc.mem_write(STACK + 0x100, bytes(4))
            at = m.call("arm_many", k, start, min(1000, first + cases - start), STACK + 0x100)
            if at or start + 1000 >= first + cases or (start + 1000 - first) % 4000 == 0:
                taken += int.from_bytes(m.uc.mem_read(STACK + 0x100, 4), "little")
            if at:
                break
        if at:
            bad.append((KERNELS[k], at - 1))
        if not quiet:
            print(f"{edition} {KERNELS[k]}: {'DIFFERENT at case %d' % (at - 1) if at else 'PASS'}, {cases} cases from {first}, {taken} in the kernel", flush=True)
    return bad


def run_recorded(edition, label, source, cases, file, first=0, kernels=range(4), quiet=False):
    """`file`: magic, the numbers of weight records, 20-byte vertices, bone matrices and positions, the two constants of
    00CF8D80, 0; the curve table; the four arrays. Taken from a memory image of the running game, never committed."""
    path, bad = build(edition, label, source), []
    data = Path(file).read_bytes()
    assert data[:4] == b"HREC"
    for k in kernels:
        taken = at = 0
        for start in range(first, first + cases, 4000):
            m = machine(path, path.parent)
            m.need(0x40000000, len(data))
            m.uc.mem_write(0x40000000, data)
            m.uc.mem_write(STACK + 0x100, bytes(4))
            at = m.call("arm_recorded", 0x40000000, k, start, min(4000, first + cases - start), STACK + 0x100)
            taken += int.from_bytes(m.uc.mem_read(STACK + 0x100, 4), "little")
            if at:
                bad.append((KERNELS[k], at - 1))
                break
        if not quiet:
            print(f"{edition} {KERNELS[k]} on recorded data: {'DIFFERENT at case %d' % (at - 1) if at else 'PASS'}, {cases} cases, {taken} in the kernel", flush=True)
    return bad


def count(edition, label, source, vertices=400, file=None):
    path = build(edition, label, source, count=True)
    m = machine(path, path.parent)
    total = [0]

    def executed(k):
        total[0] = 0
        hook = m.uc.hook_add(UC_HOOK_CODE, lambda uc, at, size, user: total.__setitem__(0, total[0] + 1))
        m.call("arm_run", k)
        m.uc.hook_del(hook)
        return total[0]
    result = {}
    if file:                                         # what one more vertex costs: 64 against 32 of the same stream
        data = Path(file).read_bytes()
        m.need(0x40000000, len(data))
        m.uc.mem_write(0x40000000, data)
        for k in range(4):
            sums = {32: 0, 64: 0}
            for vertices in sums:
                for seed in range(1, 101):
                    m.call("arm_recorded_setup", 0x40000000, k, seed * 7919, vertices)
                    sums[vertices] += executed(k)
            result[KERNELS[k]] = (sums[64] - sums[32]) / 100 / 32
        return result
    for k in range(4):
        m.call("arm_setup", k, 977, vertices)
        result[KERNELS[k]] = executed(k) / vertices
    return result


MUTANTS = {
    # name: (kernel, old text, new text)
    "light-low-word": (3, "__builtin_convertvector(low >> 15, batch_s4),\n                                                        __builtin_convertvector(high >> 15, batch_s4)",
                       "__builtin_convertvector(low >> 16, batch_s4),\n                                                        __builtin_convertvector(high >> 16, batch_s4)"),
    "light-behind": (3, "behind = ~__builtin_elementwise_min(facing, zero);", "behind = -__builtin_elementwise_min(facing, zero);"),
    "light-front": (3, "batch_byte(base[k] + (BATCH_DOUBLE_HIGH(front, front_colour, k) >> 1) +", "batch_byte(base[k] + (BATCH_DOUBLE_HIGH(front, front_colour, k) >> 1) + 1 +"),
    "light-channel": (3, "(BATCH_DOUBLE_HIGH(behind, back_colour, k) >> 1)", "(BATCH_DOUBLE_HIGH(behind, back_colour, k & 2) >> 1)"),
    "light-byte": (3, "vqshrun_n_s16((int16x8_t)sum, 4)", "vshrn_n_u16((uint16x8_t)sum, 4)"),
    "light-half": (3, "vst1q_u16((uint16_t *)(out + 16), vzip2q_u16(rg, ba));", "vst1q_u16((uint16_t *)(out + 16), vzip1q_u16(rg, ba));"),
    "light-lead": (3, "                    st32(specular + 4u * i, specular_value);\n                }\n                from", "                }\n                from"),
    "light-overlap": (3, "&& apart(diffuse, 4ull * n, specular, 4ull * n) &&", "&&"),
    "point-colour": (0, "POINT_PART(2); part[3] = POINT_PART(3);", "POINT_PART(2); part[3] = POINT_PART(2);"),
    "point-rounding": (0, "vqrshrn_high_n_s32(vqrshrn_n_s32(", "vqrshrn_high_n_s32(vqshrn_n_s32("),
    "point-negative": (0, "(int32x4_t)high, 15), vdupq_n_s16(0));", "(int32x4_t)high, 15), vdupq_n_s16(-32768));"),
    "point-strength": (0, "vqshrn_high_n_s32(vqshrn_n_s32((int32x4_t)low, 15), (int32x4_t)high, 15)", "vshrn_high_n_s32(vshrn_n_s32((int32x4_t)low, 15), (int32x4_t)high, 15)"),
    "point-saturation": (0, "sum[3] = __builtin_elementwise_add_sat(sum[3], ", "sum[3] = (sum[3] + "),
    "point-lead": (0, "for (uint32_t i = 0; i < first; ++i) st64(acc + 8u * i, mmx_paddsw(ld64(acc + 8u * i), contribution));", ""),
    "range-last": (0, "if (b != a) break;", "break;"),
    "range-first": (3, "memcpy(&a, at + (size_t)i * step, 4); if (a) break;", "break;"),
    "bias": (3, "- bias[3]};", "- bias[2]};"),
    "curve-low-bit": (1, "batch_double_high((batch_s8)square, (batch_s8)c) & even", "batch_double_high((batch_s8)square, (batch_s8)c)"),
    "curve-square": (1, "batch_double_high((batch_s8)c, (batch_s8)c) & even", "batch_double_high((batch_s8)c, (batch_s8)c)"),
    "curve-residue": (1, "((curve_h8)(square * c) >> 2) | 0x4000u", "((curve_h8)(square * c) >> 3) | 0x4000u"),
    "blend-row": (2, "r1 = vaddq_f32(r1, vmulq_laneq_f32(vld1q_f32(m + 4), w, k));", "r1 = vaddq_f32(r1, vmulq_laneq_f32(vld1q_f32(m + 8), w, k));"),
    "blend-order": (2, "r0 = vextq_f32(r0, r0, 1);", ""),
    "blend-fused": (2, "r0 = vaddq_f32(r0, vmulq_laneq_f32(vld1q_f32(m), w, k));", "r0 = vfmaq_laneq_f32(r0, vld1q_f32(m), w, k);"),
    "blend-nan": (2, "vminvq_u32(vceqq_f32(nan, nan)) == 0", "0"),
    "blend-nan-lane": (2, "nan = vmaxq_f32(nan, p);", "nan = p;"),
    "blend-bones": (2, "if (tail & 0xFF000000u) BLEND_BONE(3, 56);", ""),
    "blend-single": (2, "__builtin_expect(tail & 0xFF00u, 0)", "__builtin_expect(tail & 0xFFFF00u, 0)"),
    "blend-last": (2, "blend_batch((uint32_t)from, matrices, weights, in, out);", "blend_batch((uint32_t)from + 1u, matrices, weights, in, out);"),
    "blend-overlap": (2, "if (n > 1 && apart(out, 12ull * (uint64_t)n, in, 12ull * (uint64_t)n) &&\n        ", "if (n > 1 &&\n        "),
}


def mutants(edition, cases=6000):
    source = SOURCE.read_text(encoding="utf-8")
    alive = []
    for name, (kernel, old, new) in MUTANTS.items():
        assert source.count(old) == 1, (name, source.count(old))
        bad = run(edition, "mutant", source.replace(old, new), cases, kernels=(kernel,), quiet=True)
        print(f"{edition} mutant {name}: {'rejected at case %d' % bad[0][1] if bad else 'SURVIVED'}", flush=True)
        if not bad:
            alive.append(name)
    return alive


def main():
    edition, what = sys.argv[1], sys.argv[2]
    options = dict(a.split("=", 1) for a in sys.argv[3:])
    source = SOURCE.read_text(encoding="utf-8")
    if what.startswith("cases=") and "recorded" in options:
        sys.exit(bool(run_recorded(edition, "recorded" + options.get("label", ""), source, int(what[6:]), options["recorded"])))
    if what.startswith("cases="):
        kernels = [KERNELS.index(options["kernel"])] if "kernel" in options else range(4)
        sys.exit(bool(run(edition, "new" + options.get("label", ""), source, int(what[6:]), int(options.get("first", 0)), kernels)))
    if what == "mutants":
        sys.exit(bool(mutants(edition)))
    file = options.get("recorded")
    new = count(edition, "count-new", source, file=file)
    old = count(edition, "count-old", Path(options["source"]).read_text(encoding="utf-8"), file=file) if "source" in options else {}
    for name in KERNELS:
        print(f"{edition} {name}: {new[name]:.1f} instructions per vertex" + (f", before {old[name]:.1f}" if old else ""))


if __name__ == "__main__":
    main()
