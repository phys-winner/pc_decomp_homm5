"""android/host/mesh_pick_native.c against the production bodies of the engine's mesh test of the mouse pick
(Tribes of the East 0x00C86660 and its twins in 1.6 and 2.1).

Both run on the same guest memory with random meshes: tiny and huge values, NaN and infinities, points on the ray's axis,
edges of no length, indices outside the vertices, overlapping lists, three x87 control words, loop counters around the
hand-over. Compared: all registers, the x87 stack's height and its last comparison, every guest call with its arguments, all guest memory with
the stack. The kernel counts what its loops did themselves.

With HOMM5_SERIAL the same probe runs as an ARM64 program on the device."""
import functools
import json
import subprocess
import sys
import unittest

import android_probe
from test_depth_sort import EXTRACT, HOST_SHIM
from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT

sys.path.insert(0, str(ROOT / "tools"))
from fpu_cache import HELPERS                         # the x87 of the body in Tribes of the East

HERE = ROOT / "build/tests/mesh-pick"
SOURCE = ROOT / "android/host/mesh_pick_native.c"
BODIES = {"toe": "00C86660", "vanilla": "004BF9F0", "hof": "00C00960"}
NAMES = ("00473740", "00478D00", "0047AB60", "00879240", "00C445C0", "00C86170", "00C86340")
CONSTANTS = ("00E652E0", "00E0BE10", "00F7ADCC")

PROBE = r'''
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "recomp_types.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "CHECK %s line %d\n", #x, __LINE__); exit(3); } } while (0)
uint32_t g_eax,g_ecx,g_edx,g_ebx,g_esp,g_esi,g_edi,g_ebp;
uint32_t g_flag_k,g_flag_a,g_flag_b,g_flag_cf,g_cur_func,g_backedges;
uint32_t g_enter_trace[1024],g_enter_idx;
uint16_t g_fpu_cw,g_fpu_sw,g_fpu_tw; unsigned g_fpu_top_bias; int g_fp_top,void_fpu_cmp;
double g_st_win[RECOMP_X87_SLOTS]; int64_t g_st_i64_win[RECOMP_X87_SLOTS]; int g_fp_sp=RECOMP_X87_SLOTS/2;
uint64_t g_fp_round_mask,g_fp_store_mask;
void (*recomp_yield_hook)(void);
unsigned long long native_n[3]; unsigned refused[2];
enum { BASE=0x20000000u, SPAN=0x100000u, SP=BASE+0x8000u, OBJ=BASE+0x9000u, POS=BASE+0x10000u, EDGE=BASE+0x40000u,
       TRI=BASE+0x50000u, PLANE=BASE+0x80000u, VALUES=BASE+0xC0000u };
int void_vm_readable(uint32_t a, uint32_t n){(void)a;(void)n;return 1;}
int void_vm_writable(uint32_t a, uint32_t n){(void)a;(void)n;return 1;}
static const char *folder=".";
const char *void_data_dir(void){return folder;}
void void_log(const char *f, ...){va_list a;va_start(a,f);vfprintf(stdout,f,a);va_end(a);printf("\n");}
typedef struct {uint32_t kind,a,b,c,d;} event;
static event events[2][8192]; static unsigned events_n[2], side, hooks[2];
static uint32_t points_at, values_at; static float row[2][4];
static void note(uint32_t kind,uint32_t a,uint32_t b,uint32_t c,uint32_t d){CHECK(events_n[side]<8192);events[side][events_n[side]++]=(event){kind,a,b,c,d};}
static void clobber(uint32_t eax){g_eax=eax;g_ecx=0x11112222u;g_edx=0x0F0F0F0Fu;g_flag_k=FK_TEST;g_flag_a=3;g_flag_b=5;g_flag_cf=1;}
void sub_0047AB60(void){uint32_t v=g_ecx,n=MEM32(g_esp+4);note(1,v,n,0,0);MEM32(v)=points_at;MEM32(v+4)=points_at+8*n;MEM32(v+8)=points_at+8*n;clobber(1);g_esp+=8;}
void sub_00473740(void){uint32_t to=MEM32(g_esp+4),which=MEM32(g_esp+8)!=OBJ;note(2,g_ecx,to,which,0);memcpy((void*)(uintptr_t)ADDR(to),row[which],16);clobber(to);g_esp+=12;}
void sub_00478D00(void){uint32_t v=g_ecx,n=MEM32(g_esp+8);note(3,v,MEM32(g_esp+4),n,0);MEM32(v)=values_at;MEM32(v+4)=values_at+4*n;MEM32(v+8)=values_at+4*n;clobber(2);g_esp+=12;}
void sub_00879240(void){note(4,MEM32(g_esp+4),0,0,0);clobber(3);g_esp+=4;}
void sub_00C86170(void){note(5,g_ecx,MEM32(g_esp+4),MEM32(g_esp+8)^MEM32(g_esp+12),MEM32(g_esp+16));clobber(MEM32(g_esp+4)+1);g_esp+=20;}
void sub_00C86340(void){note(6,g_ecx,MEM32(g_esp+4),MEM32(g_esp+8),0);clobber(MEM32(g_esp+4)+2);g_esp+=12;}
void sub_00C445C0(void){note(7,g_ecx,MEM32(g_esp+4),0,0);clobber(4);g_esp+=8;}
void sub_00C86660(void){CHECK(!"original entry");}
recomp_func_t void_resolve(uint32_t va){(void)va;CHECK(!"address");return 0;}
void oracle_pick(void); void void_mesh_pick_dispatch(void);
static void yield(void){++hooks[side];CHECK(g_backedges<0x10000u);}
static uint32_t rng;
static uint32_t rnd(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
static float number(unsigned kind){
    uint32_t r=rnd();
    if(kind==1){float f;uint32_t b=(r&0x807FFFFFu)|((r>>23)%40+107)<<23;memcpy(&f,&b,4);return f;}
    if(kind==2&&r%211==0){static const uint32_t odd[]={0x7F800000u,0xFF800000u,0x7FC00001u,0xFFC12345u,1u,0x80000001u,0x7F7FFFFFu,0x80000000u};float f;memcpy(&f,odd+rnd()%8,4);return f;}
    if(kind==4){float f;uint32_t b=(r&0x807FFFFFu)|(rnd()%255u)<<23;memcpy(&f,&b,4);return f;}      /* the whole range of the exponent */
    return (float)((int)(r%(kind==3?9:4001))-(kind==3?4:2000))*(kind==3?0.25f:0.00731f);
}
typedef struct {unsigned vertices,edges,count,kind,shape;uint32_t seed,counter;int hook;} scene;
static void prepare(const scene *s){
    memset((void*)(uintptr_t)ADDR(BASE),0xA5,SPAN);rng=s->seed|1u;events_n[side]=0;points_at=PLANE;values_at=VALUES;
    for(unsigned i=0;i<3*s->vertices;++i){float f=number(s->kind);memcpy((void*)(uintptr_t)ADDR(POS+4*i),&f,4);}
    for(unsigned i=0;i<2*s->edges;++i)MEM16(EDGE+2*i)=(uint16_t)(rnd()%s->vertices);
    if(s->shape&1)for(unsigned i=0;i<s->edges;i+=1+rnd()%9)MEM16(EDGE+4*i)=MEM16(EDGE+4*i+2);          /* an edge of no length */
    if((s->shape&2)&&s->edges)MEM16(EDGE+2*(rnd()%(2*s->edges)))=(uint16_t)(s->vertices+rnd()%40);      /* outside the vertices */
    for(unsigned i=0;i<3*s->count;++i)MEM16(TRI+2*i)=(uint16_t)(rnd()%(s->edges?s->edges:1)|(rnd()&0x8000u));
    if(s->shape&4){points_at=POS+4*(rnd()%(s->vertices*3+1));}                                          /* lists that overlap */
    if((s->shape&2)&&rnd()&1)values_at=points_at+8*s->vertices;                                         /* read by the index outside */
    if(s->shape&8)values_at=rnd()&1?points_at+4*(rnd()%(s->vertices+1)):EDGE+4*(rnd()%(s->edges+1));
    for(unsigned k=0;k<8;++k)row[k/4][k%4]=number(s->kind==2?0:s->kind);
    if(s->shape&16)row[0][3]=row[1][3]=0;
    uint32_t mesh=OBJ+0x100u,vector=OBJ+0x200u,parts=OBJ+0x300u;
    MEM32(mesh)=vector;MEM32(mesh+4)=parts;MEM32(mesh+8)=OBJ+0x400u;
    MEM32(vector)=POS;MEM32(vector+4)=POS+12*s->vertices;MEM32(parts)=EDGE;MEM32(parts+4)=EDGE+4*s->edges;
    MEM32(parts+0xC)=TRI;MEM32(parts+0x10)=TRI+6*s->count;
    if(s->shape&32)MEM32(vector+4)=POS;                                                                 /* no vertices */
    uint32_t p=SP;MEM32(p)=RECOMP_RETADDR;MEM32(p+4)=mesh;MEM32(p+8)=OBJ+0x500u;MEM32(p+12)=OBJ+0x600u;
    g_eax=0xEE112233u;g_ecx=OBJ;g_edx=0x66u;g_ebx=0x1234u;g_esp=SP;g_esi=0x5678u;g_edi=0x9ABCu;g_ebp=0xDEF0u;g_fp_top=0;void_fpu_cmp=9;
    g_flag_k=FK_CMP;g_flag_a=5;g_flag_b=7;g_flag_cf=1;g_cur_func=0;g_backedges=s->counter;recomp_yield_hook=s->hook?yield:NULL;hooks[side]=0;
}
static uint8_t expected[SPAN]; static unsigned fails;
static int compare(const scene *s){
    uint32_t r[2][11],c[2];int bad=0;
    for(side=0;side<2;++side){
        prepare(s);if(side)void_mesh_pick_dispatch();else oracle_pick();
        uint32_t v[]={g_eax,g_ecx,g_edx,g_ebx,g_esp,g_esi,g_edi,g_ebp,(uint32_t)g_fp_top,(uint32_t)g_fp_sp,(uint32_t)void_fpu_cmp};memcpy(r[side],v,sizeof v);c[side]=g_backedges;
        if(!side)memcpy(expected,(void*)(uintptr_t)ADDR(BASE),SPAN);
    }
    side=1;
    if(memcmp(r[0],r[1],sizeof r[0]))bad=1;
    if(events_n[0]!=events_n[1]||memcmp(events[0],events[1],events_n[0]*sizeof(event)))bad|=2;
    if((!hooks[0]&&!hooks[1]&&c[0]!=c[1])||(hooks[0]&&!hooks[1]&&c[1]>=0x10000u)||(!hooks[0]&&hooks[1]))bad|=4;
    const uint8_t *now=(const uint8_t*)(uintptr_t)ADDR(BASE);uint32_t where=0;
    for(uint32_t i=0;i<SPAN;++i)if(now[i]!=expected[i]){bad|=8;where=BASE+i;break;}
    if(bad&&fails++<6)fprintf(stderr,"DIFFERENTIAL FAIL bits %d seed %u vertices %u edges %u triangles %u kind %u shape %u counter %u/%u/%u hooks %u/%u events %u/%u at %08x eax %x/%x ecx %x/%x edx %x/%x\n",
        bad,s->seed,s->vertices,s->edges,s->count,s->kind,s->shape,s->counter,c[0],c[1],hooks[0],hooks[1],events_n[0],events_n[1],where,r[0][0],r[1][0],r[0][1],r[1][1],r[0][2],r[1][2]);
    return bad;
}
static void page(uint32_t at){
#ifdef _WIN32
    VirtualAlloc((void*)(uintptr_t)(at&~0xFFFFu),0x10000u,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
#else
    static uint32_t done[4];static unsigned n;for(unsigned i=0;i<n;++i)if(done[i]==at>>16)return;done[n++]=at>>16;
    CHECK(mmap(GPTR(at&~0xFFFFu),0x10000u,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0)!=MAP_FAILED);
#endif
}
int main(int argc,char **argv){
    if(argc>1)folder=argv[1];
#ifdef _WIN32
    CHECK(VirtualAlloc((void*)(uintptr_t)BASE,SPAN,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE)==(void*)(uintptr_t)BASE);
#else
    CHECK(mmap(GPTR(BASE),SPAN,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0)==GPTR(BASE));
#endif
    page(LEAST);page(NONE);page(SIGNS);
    double least=1e-6;memcpy((void*)(uintptr_t)ADDR(LEAST),&least,8);MEM32(NONE)=0;MEM32(SIGNS)=0x3F800000u;MEM32(SIGNS+4)=0xBF800000u;
    static const uint16_t words[]={0x0C7F,0x027F,0x0E7F,0x007F};           /* the game's; double; double cut; single to nearest */
    unsigned cases=0,crossed=0,hits=0;
    for(unsigned w=0;w<4;++w){
        g_fpu_cw=words[w];fp_cw_masks(g_fpu_cw);
        for(unsigned k=0;k<ROUNDS;++k){
            rng=(w*65537u+k+1u)*0x9E3779B1u|1u;
            scene s={.vertices=1+rnd()%(k%5?60:900),.seed=k*31u+w+1u,.kind=k%5,.shape=rnd()&17u,.hook=k%3!=0};
            s.edges=k%19==0?k%6:1+rnd()%(k%7?100:1500);s.count=k%17==0?k%5:1+rnd()%(k%7?90:1400);
            if(k%23==0)s.shape|=2u;
            if(k%29==0)s.shape|=4u;
            if(k%31==0)s.shape|=8u;
            if(k%37==0)s.shape|=32u;
            const uint32_t total=s.vertices+s.edges+s.count;
            s.counter=k%3==1?0x10000u-rnd()%(total+20u):rnd()%0x8000u;
            compare(&s);++cases;crossed+=hooks[0]!=0;hits+=events_n[0]>6;if(fails>40)return 1;
        }
    }
    if(fails)return 1;
    printf("PASS %u cases, %u with a hand-over, %u with a hit; native: vertices %llu edges %llu triangles %llu; refused %u %u\n",cases,crossed,hits,native_n[0],native_n[1],native_n[2],refused[0],refused[1]);
    return 0;
}
'''


def addresses(edition):
    if edition == "toe":
        return {name: name for name in NAMES + CONSTANTS + (BODIES["toe"],)}
    from port_patches import load_contract
    table = load_contract(edition)["addresses"]
    return {name: table[name] for name in NAMES + CONSTANTS + (BODIES["toe"],)}


@functools.lru_cache(maxsize=None)
def production_body(edition):
    result = subprocess.run([sys.executable, "-X", "utf8", "-c", EXTRACT, str(HERE / ("bodies-" + edition) / "prepared"), edition, BODIES[edition]],
                            cwd=ROOT, capture_output=True, text=True, timeout=600, creationflags=0x08000000 if sys.platform == "win32" else 0)
    if result.returncode:
        raise AssertionError(result.stdout + result.stderr)
    return json.loads(result.stdout)[BODIES[edition]]


def kernel_source(mutant, edition, out):
    source = SOURCE
    if edition != "toe":
        from port_patches import adapt_host_source
        source, _ = adapt_host_source(SOURCE, out, edition)
    text = source.read_text(encoding="utf-8")
    for old, new in mutant or ():
        assert text.count(old) == 1, old
        text = text.replace(old, new, 1)
    # what the loops did themselves: the probe prints it
    done = "return mp_any(bad) ? 0 : n;"
    assert text.count(done) == 2 and text.count("#undef MP_SIGN\n    return n;") == 1
    for k in range(2):
        text = text.replace(done, "if (mp_any(bad)) { ++refused[%d]; return 0; } native_n[%d] += n; return n;" % (k, k), 1)
    text = text.replace("#undef MP_SIGN\n    return n;", "#undef MP_SIGN\n    native_n[2] += n; return n;")
    return text.replace("typedef float mp_f4", "extern unsigned long long native_n[3]; extern unsigned refused[2];\ntypedef float mp_f4", 1)


def write(out, edition, mutant, pc=True):
    out.mkdir(parents=True, exist_ok=True)
    table = addresses(edition)
    probe = PROBE
    for toe, mapped in table.items():
        probe = probe.replace("sub_" + toe, "sub_" + mapped)
    declare = "".join("void sub_%s(void);\n" % table[name] for name in NAMES)
    header = (ROOT / "android/runtime/recomp_types.h").read_text(encoding="utf-8")
    files = {
        "recomp_types.h": pc_header(header) if pc else header,
        "host.h": HOST_SHIM,
        "native_mode.h": (ROOT / "android/host/native_mode.h").read_text(encoding="utf-8"),
        "oracle.c": '#include "recomp_types.h"\n' + HELPERS + declare + production_body(edition).replace("sub_" + BODIES[edition], "oracle_pick"),
        "kernel.c": kernel_source(mutant, edition, out),
        "probe.c": "".join("#define %s 0x%su\n" % (name, table[at]) for name, at in zip(("LEAST", "NONE", "SIGNS"), CONSTANTS)) + probe,
    }
    for name, text in files.items():
        (out / name).write_text(text, encoding="utf-8")


def run(out, mutant=None, edition="toe", rounds=2500, original=False):
    write(out, edition, mutant)
    env, linker = environment("x86")
    flags = [CLANG, "/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS", "/clang:--target=i686-pc-windows-msvc",
             "/clang:-fno-strict-aliasing", "/clang:-fwrapv", "/clang:-ffp-contract=off", "/clang:-msse2", "/DVOID_GUEST_BASE=0",
             "/DRECOMP_X87_WINDOW", "/DRECOMP_X87_LEAN", "/DROUNDS=%d" % rounds, "/I", str(ROOT / "android/runtime")]
    for name in ("oracle", "kernel"):
        command([*flags, "/DRECOMP_GENERATED_CODE", "/DRECOMP_LOCAL_REGS", "/DRECOMP_PLAIN_MEMORY", "/c", name + ".c",
                 "/Fo" + name + ".obj"], out, env)
    command([*flags, "/c", "probe.c", "/Foprobe.obj"], out, env)
    command([linker, "/nologo", "probe.obj", "oracle.obj", "kernel.obj", "/OUT:probe.exe", "/BASE:0x70000000",
             "/DYNAMICBASE:NO", "/FIXED", "/STACK:4194304"], out, env)
    folder = out / "data"
    folder.mkdir(exist_ok=True)
    (folder / "mesh-pick-original").write_text("1" if original else "0")
    return command([out / "probe.exe", folder], out, env, check=False)


def run_arm64(out, edition, rounds=1500):
    write(out, edition, None, pc=False)
    flags = [android_probe.CLANG, "--target=aarch64-linux-android30", "-std=gnu11", "-O2", "-w", "-fno-strict-aliasing", "-fwrapv",
             "-ffp-contract=off", "-fno-math-errno", "-DRECOMP_X87_WINDOW", "-DRECOMP_X87_LEAN", "-DROUNDS=%d" % rounds, "-I", str(ROOT / "android/runtime")]
    for name in ("oracle", "kernel"):
        command([*flags, "-DRECOMP_GENERATED_CODE", "-DRECOMP_LOCAL_REGS", "-DRECOMP_PLAIN_MEMORY", "-c", name + ".c", "-o", name + ".o"], out, None)
    command([*flags, "-static", "probe.c", "oracle.o", "kernel.o", "-lm", "-o", "probe"], out, None)
    return android_probe.run_probe(out / "probe", ("/data/local/tmp",), timeout=280)


class MeshPickTest(unittest.TestCase):
    def passed(self, result, edition):
        self.assertEqual(result.returncode, 0, result.stdout[-2000:] + result.stderr[-3000:])
        line = next(x for x in result.stdout.splitlines() if x.startswith("PASS"))
        words = line.split()
        for name in ("vertices", "edges", "triangles"):
            self.assertGreater(int(words[words.index(name) + 1].rstrip(";")), 100000, line)
        print(edition, line)

    def test_three_engines_on_the_device(self):
        android_probe.require_serial()
        for edition in BODIES:
            with self.subTest(edition=edition):
                self.passed(run_arm64(HERE / ("arm64-" + edition), edition), edition + " arm64")

    def test_three_engines(self):
        for edition in BODIES:
            with self.subTest(edition=edition):
                self.passed(run(HERE / ("exact-" + edition), edition=edition), edition)

    def test_constants_of_the_images(self):
        import struct
        for edition, table in ((e, addresses(e)) for e in BODIES):
            path = ROOT / "generated" / ("" if edition == "toe" else edition) / "input/H5_Game.exe"
            if not path.is_file():
                self.skipTest("no engine image")
            data = path.read_bytes()
            pe = struct.unpack_from("<I", data, 0x3C)[0]
            sections = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
            base = struct.unpack_from("<I", data, pe + 52)[0]

            def at(name, form):
                rva = int(table[name], 16) - base
                for i in range(struct.unpack_from("<H", data, pe + 6)[0]):
                    size, start, raw, offset = struct.unpack_from("<IIII", data, sections + 40 * i + 8)
                    if start <= rva < start + max(size, raw):
                        return struct.unpack_from(form, data, offset + rva - start)
            self.assertEqual((at("00E652E0", "<d"), at("00E0BE10", "<f"), at("00F7ADCC", "<2f")), ((1e-6,), (0.0,), (1.0, -1.0)), edition)

    def test_mutants_are_rejected(self):
        mutants = {
            "precision": [("mp_cut(mp_cut(z * m[2], pc) + mp_cut(y * m[1], pc), pc)", "mp_cut(z * m[2] + mp_cut(y * m[1], pc), pc)")],
            "sum": [("mp_cut(z * m[2], pc) + mp_cut(y * m[1], pc), pc);\n    sum = mp_cut(sum + mp_cut(x * m[0], pc), pc);",
                     "mp_cut(z * m[2], pc) + mp_cut(x * m[0], pc), pc);\n    sum = mp_cut(sum + mp_cut(y * m[1], pc), pc);")],
            "axis": [("sl < eps, sh < eps", "sl <= -eps, sh <= -eps")],
            "zero": [("l == zero, h == zero", "l == zero, l == zero")],
            "ends": [("mp_cut(MP_LOW(ay) * MP_LOW(bx), cut), cut)", "mp_cut(MP_LOW(ay) * MP_LOW(ax), cut), cut)")],
            "known": [("if (__builtin_reduce_max(high) >= known) return 0;", "")],
            "overlap": [("!mp_apart(to, out, from, in) || ", "")],
            "direction": [("^ (uint32_t)(t[k] >> 8))", ")")],
            "last": [("bytes / 6u - 1u", "bytes / 6u")],
            "counter": [("ebp = 12u * edi;\n    MP_PASSED(edi);", "ebp = 12u * edi;")],
        }
        for name, mutant in mutants.items():
            with self.subTest(mutant=name):
                result = run(HERE / ("mutant-" + name), mutant, rounds=1200)
                self.assertNotEqual(result.returncode, 0, name + "\n" + result.stdout[-500:])
                self.assertRegex(result.stderr, "DIFFERENTIAL FAIL|CHECK events_n")


if __name__ == "__main__":
    unittest.main()
