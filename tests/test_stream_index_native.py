"""The vertex stream and the index expansion (android/host/vertex_stream_native.c, index_native.c) versus each
edition's production bodies: random meshes on the state harness of test_vertex_native.py (registers, flags, MMX,
branch counter, trace, every callee and hand-over snapshot, guest memory)."""
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import unittest

import test_vertex_native as base
from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT
from editions import generated_root

HERE = ROOT / "build/tests/stream-index-native"
HOST = ROOT / "android/host"
EDITIONS = ("toe", "vanilla", "hof")
# entry, light callee; entry, callees, globals: the constants of the two sources (config/*.patches.json).
STREAM = {"toe": ("00CF9BE0", "00CFA830"), "vanilla": ("00BE4DB0", "00BE5A00"), "hof": ("008FEBF0", "008FF9D0")}
INDEX = {"toe": ("00C362E0", "00C357A0", "00C67B90", 0x10D755E, 0x10029A8),
         "vanilla": ("00B26D30", "00B260A0", "00BBBBB0", 0x10B5F2E, 0xFC5140),
         "hof": ("00ACC430", "00ACB7C0", "00B61670", 0x1042592, 0xF3D35C)}
UNITS = {"toe": {"00CF9BE0": "game_0701.c", "00C362E0": "game_0641.c"},
         "vanilla": {"00BE4DB0": "game_0642.c", "00B26D30": "game_0582.c"},
         "hof": {"008FEBF0": "game_0411.c", "00ACC430": "game_0555.c"}}

BODY = r'''
static int seen_native;
/* 00CFA830: thiscall, nine arguments. Fills the caller's record: a mask, a constant byte, two alpha tables, two
 * colour vectors; the light words are in the caller's own vector. */
void STREAM_LIGHT(void) {
    record(1);
    uint32_t self=g_ecx;
    if(light_constant){MEM32(self)=0;MEM32(self+4)=constant_word;MEM32(self+8)=MEM32(self+12)=self+4u;}
    else {MEM32(self)=UINT32_MAX;MEM32(self+4)=constant_word;MEM32(self+8)=alpha_at[1];MEM32(self+12)=alpha_at[0];}
    MEM32(self+16)=COLOUR_VECTOR+16;MEM32(self+20)=COLOUR_VECTOR;
    g_eax=0xA0A0A0A0u;g_ecx=0x51515151u;g_edx=0xC2C2C2C2u;g_esp+=40;
}
void INDEX_FLUSH(void) {record(2);g_eax=0x77u;g_ecx^=5u;g_edx=0x99u;g_esp+=4;}
void INDEX_TOUCH(void) {record(3);g_esp+=4;}
/* The device's SetIndices and the buffer's Lock, as the engine reaches them when its buffer is full. */
static void device_set(void) {record(4);g_eax=0;g_ecx=0x12121212u;g_edx=0x34343434u;g_esp+=12;}
static void buffer_lock(void) {record(5);MEM32(MEM32(g_esp+16))=OUTPUT+4u*(MEM32(g_esp+20)>>13&7u);g_eax=0;g_ecx=0x56565656u;g_edx=0x78787878u;g_esp+=24;}
void (*void_resolve(uint32_t va))(void) {return va==SET_CODE?device_set:va==LOCK_CODE?buffer_lock:NULL;}
/* The oracle takes the lifted loops, not the build's own fast region (tools/index_region.py). */
static int h5_index_region_host_ok(uint32_t a,uint32_t b,uint32_t n) {(void)a;(void)b;(void)n;return 0;}
#include "oracle.h"
void void_vertex_stream(void),void_index_native(void);
void STREAM_BODY(void) {oracle_stream();}
void INDEX_BODY(void) {oracle_index();}
'''
SETUP = r'''
#define FILL (bench_n>200u?bench_n:200u)
static void setup_stream(uint32_t seed,unsigned alias) {
    common_setup(seed);
    static const uint32_t counts[]={0,1,2,7,8,9,10,16,17,18,24,25,33,34,50,62,100,200};
    uint32_t n=counts[rnd()%18u],top=1u+rnd()%255u;if(n>=62u&&rnd()%4u)recomp_yield_hook=NULL;if(bench_n)n=bench_n;
    for(uint32_t i=0;i<0x1040u;i+=4)MEM32(POSITIONS+i)=rnd();
    for(uint32_t i=0;i<FILL;i++){MEM16(INDICES+2*i)=(uint16_t)(bench_n?i%256u:rnd()%top);MEM32(LIGHTS+4*i)=rnd();MEM32(COLOURS+4*i)=rnd();MEM32(COLOURS+0x800+4*i)=rnd();}
    for(uint32_t i=0;i<FILL*20u;i+=4)MEM32(VERTICES+i)=rnd();
    for(uint32_t i=0;i<512;i+=4)MEM32(ALPHAS+i)=rnd();
    alpha_at[0]=ALPHAS;alpha_at[1]=ALPHAS+256;light_constant=rnd()&1;constant_word=rnd();
    uint32_t out=OUTPUT+4u*(rnd()%8u);
    MEM32(INDEX_VECTOR)=INDICES;MEM32(INDEX_VECTOR+4)=INDICES+2u*n;MEM32(LIVE)=POSITIONS;MEM32(LIGHT_VECTOR)=LIGHTS;
    MEM32(COLOUR_VECTOR)=COLOURS;MEM32(COLOUR_VECTOR+16)=COLOURS+0x800;
    if(rnd()%4u==0)MEM32(LIVE)=POSITIONS+0x1000u-12u*top+rnd()%5u;   /* the positions end where a page does */
    switch(alias%10){                                 /* what must stay with the one-vertex loop */
    case 1:out=POSITIONS+12u*(rnd()%200u);break;
    case 2:out=VERTICES+20u*(rnd()%60u);break;
    case 3:MEM32(LIGHT_VECTOR)=OUTPUT+4u*(rnd()%60u);break;
    case 4:out=INDICES+2u*(rnd()%60u);break;
    case 5:alpha_at[rnd()&1]=OUTPUT+(rnd()%2000u);light_constant=0;break;
    case 6:MEM32(COLOUR_VECTOR)=OUTPUT+4u*(rnd()%60u);break;
    case 7:out=STACK_TOP-0x2Cu-32u*n-4u*(rnd()%3u);break;   /* right below the frame */
    default:break;
    }
    MEM32(MODE)=0;MEM8(MODE+2)=(uint8_t)(rnd()%3u);MEM8(MODE+3)=(uint8_t)(rnd()&1);
    g_esp=STACK_TOP;MEM32(g_esp)=RECOMP_RETADDR;
    MEM32(g_esp+4)=VERTICES;MEM32(g_esp+8)=INDEX_VECTOR;MEM32(g_esp+12)=LIGHT_VECTOR;
    MEM32(g_esp+16)=rnd();MEM32(g_esp+20)=rnd();MEM32(g_esp+24)=MODE;MEM32(g_esp+28)=rnd();MEM32(g_esp+32)=rnd();
    g_ecx=out;g_edx=LIVE;
}
static void setup_index(uint32_t seed,unsigned alias) {
    common_setup(seed);
    static const uint32_t counts[]={1,2,5,10,11,21,22,23,24,26,27,32,33,43,44,64,65,100,200,340};
    uint32_t triangles=counts[rnd()%20u],used=rnd()%40u;if(triangles>70u||rnd()%2u)recomp_yield_hook=NULL;
    if(!(rnd()%5u))triangles=1u+rnd()%341u;if(bench_n)triangles=bench_n/3u;
    uint32_t source=INDICES+2u*(rnd()%16u),locked=OUTPUT+4u*(rnd()%4u);
    for(uint32_t i=0;i<3u*triangles+32u;i++)MEM16(INDICES+2*i)=(uint16_t)rnd();
    if(alias%8==1)source=locked+12u*used+2u*(rnd()%200u);
    if(alias%8==2)source=locked+12u*used-2u*(rnd()%(3u*triangles+8u));
    MEM32(OBJECT+4)=LIST;MEM32(OBJECT+8)=LIST+4u*(1u+rnd()%4u);for(unsigned i=0;i<4;i++)MEM32(LIST+4*i)=BUFFER;
    MEM32(INDEX_DEVICE)=DEVICE;MEM32(DEVICE)=VTABLE;MEM32(VTABLE+0x1A0)=SET_CODE;MEM32(VTABLE+0x2C)=LOCK_CODE;
    MEM32(BUFFER+12)=DEVICE;MEM32(BUFFER+16)=rnd()%4u?locked:0u;MEM32(BUFFER+20)=rnd();
    MEM32(OBJECT+16)=used;MEM32(OBJECT+20)=rnd()%3u?used+triangles+rnd()%50u:used+rnd()%(triangles+1u);if(MEM32(OBJECT+20)<30u)MEM32(OBJECT+20)=30u+used;
    MEM32(OBJECT+28)=rnd()%4096u;MEM32(OBJECT+40)=rnd()%1000u;
    uint32_t type=rnd()%3u;MEM32(OBJECT+44)=rnd()%3u;
    MEM8(INDEX_FLAG)=(uint8_t)(rnd()&1);MEM8(INDEX_FLAG+1)=(uint8_t)(rnd()&1);
    g_esp=STACK_TOP;MEM32(g_esp)=RECOMP_RETADDR;
    MEM32(g_esp+4)=source;MEM32(g_esp+8)=rnd()%50u?triangles:0u;MEM32(g_esp+12)=rnd()%3u?rnd()%100000u:rnd();MEM32(g_esp+16)=rnd()%5000u;MEM32(g_esp+20)=type;
    g_ecx=OBJECT;
}
'''
MAIN = r'''
int main(int argc,char **argv) {
    uint32_t cases=argc>1?(uint32_t)strtoul(argv[1],NULL,0):4000u,first=argc>2?(uint32_t)strtoul(argv[2],NULL,0):0u;
    for(uint32_t i=first;i<first+cases;i++) {
        case_number=(int)i;
        if(compare(setup_stream,STREAM_BODY,void_vertex_stream,i*0x9E3779B9u+3u,i%10u,"stream"))return 2;
        if(compare(setup_index,INDEX_BODY,void_index_native,i*0x9E3779B9u+5u,i%8u,"index"))return 2;
    }
    printf("PASS %u cases of each: registers, flags, MMX, trace, callee and hand-over snapshots, guest memory\n",cases);
    return 0;
}
'''


def harness():
    text = base.HARNESS.replace("LOW_BYTES = 0x200000", "LOW_BYTES = 0x40000")
    for old, new in (("0x1E0000+i", "0x38000+i"), ("0x1F0000", "0x3F000"), ("g_ebx=rnd();g_esp=0x80000", "g_ebx=rnd();g_esp=STACK_TOP"),
                     ("for(size_t i=0;i<n;i++){h^=p[i];h*=1099511628211ull;}", "for(size_t i=0;i<n;i+=8){uint64_t v;memcpy(&v,p+i,8);h^=v;h*=1099511628211ull;h^=h>>29;}")):
        assert text.count(old) == 1, old
        text = text.replace(old, new)
    front = text[:text.index("/* 00738840: thiscall vector resize")]
    middle = text[text.index("static uint8_t input_memory[SAVED_BYTES];"):text.index("static uint16_t special_word(void)")]
    common = text[text.index("static const uint16_t control_words[]"):text.index("}\n", text.index("    events=0;\n", text.index("static void common_setup("))) + 2]
    compare = text[text.index("static int case_number;"):text.index("static double seconds(void)")]
    regions = """
enum {SAVED_BYTES=LOW_BYTES+16};
static void save_regions(uint8_t *to){memcpy(to,memory,LOW_BYTES);memcpy(to+LOW_BYTES,memory+INDEX_FLAG,16);}
static void load_regions(const uint8_t *from){memcpy(memory,from,LOW_BYTES);memcpy(memory+INDEX_FLAG,from+LOW_BYTES,16);}
"""
    layout = """
enum {STACK_TOP=0x20000,POSITIONS=0x1000,INDICES=0x3000,LIGHTS=0x5000,COLOURS=0x6000,VERTICES=0x8000,ALPHAS=0xA000,
      INDEX_VECTOR=0xB000,LIVE=0xB100,LIGHT_VECTOR=0xB200,COLOUR_VECTOR=0xB300,MODE=0xB400,OBJECT=0xC000,LIST=0xC100,BUFFER=0xC200,DEVICE=0xC300,VTABLE=0xC400,
      SET_CODE=0x00401000,LOCK_CODE=0x00402000,      OUTPUT=0x24000};
static uint32_t alpha_at[2],light_constant,constant_word;
"""
    front = front.replace('#include "recomp_types.h"\n', '#include "recomp_types.h"\n' + layout, 1)
    return front + BODY + regions + middle + common + SETUP + compare + MAIN


class StreamIndexTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cache = HERE / "production.json"
        spec = {"units": UNITS, "output": str(HERE / "prepared")}
        digest = hashlib.sha256((json.dumps(spec, sort_keys=True) + base.EXTRACT).encode())
        for edition, units in UNITS.items():
            for unit in sorted(units.values()):
                digest.update((generated_root(edition) / "game-x86" / unit).read_bytes())
        for path in ("tools/build_android.py", "tools/index_region.py", "tools/protocol_transform.py", "tools/x87_locals.py", "android/runtime/recomp_types.h"):
            digest.update((ROOT / path).read_bytes())
        if cache.is_file() and json.loads(cache.read_text())["key"] == digest.hexdigest():
            cls.bodies = json.loads(cache.read_text())["bodies"]
            return
        HERE.mkdir(parents=True, exist_ok=True)
        done = subprocess.run([sys.executable, "-X", "utf8", "-B", "-c", base.EXTRACT], cwd=ROOT, input=json.dumps(spec), capture_output=True,
                              text=True, encoding="utf-8", timeout=1800, creationflags=subprocess.CREATE_NO_WINDOW)
        if done.returncode:
            raise AssertionError(done.stdout + done.stderr)
        cls.bodies = json.loads(done.stdout)
        cache.write_text(json.dumps({"key": digest.hexdigest(), "bodies": cls.bodies}))

    def files(self, edition, name, change=None, arch="x64"):
        out = HERE / (edition + name)
        out.mkdir(parents=True, exist_ok=True)
        stream, light = STREAM[edition]
        index, flush, touch, flag, device = INDEX[edition]
        names = "#define STREAM_LIGHT sub_%s\n#define INDEX_FLUSH sub_%s\n#define INDEX_TOUCH sub_%s\n#define STREAM_BODY sub_%s\n#define INDEX_BODY sub_%s\n#define INDEX_FLAG 0x%Xu\n#define INDEX_DEVICE 0x%Xu\n" % (
            light, flush, touch, stream, index, flag, device)
        oracle = [self.bodies[edition + ":" + a].replace("void sub_" + a + "(void) {", "void oracle_" + role + "(void) {", 1)
                  for a, role in ((stream, "stream"), (index, "index"))]
        sources = {n: (HOST / n).read_text(encoding="utf-8") for n in ("vertex_stream_native.c", "index_native.c")}
        if change:
            source, old, new = change
            assert sources[source].count(old) == 1, old
            sources[source] = sources[source].replace(old, new)
        header = (ROOT / "android/runtime/recomp_types.h").read_text()
        model = "".join("#define " + f[2:].replace("=", " ", 1) + "\n" for f in self.bodies[edition + ":defines"])
        trace = "#define RECOMP_X87_WINDOW\n#define RECOMP_TRACE"
        number = str(EDITIONS.index(edition))
        text = {"probe.c": harness().replace("#define RECOMP_X87_WINDOW", '#include "names.h"\n' + trace, 1), "oracle.h": "\n".join(oracle),
                "names.h": names, "model.h": model, "native_mode.h": (HOST / "native_mode.h").read_text(encoding="utf-8"),
                "instruction_math.h": (ROOT / "android/runtime/instruction_math.h").read_text(encoding="utf-8"),
                "host.h": base.NATIVE_HOST.replace("#define RECOMP_X87_WINDOW", trace),
                "recomp_types.h": '#include "model.h"\n' + (pc_header(header) if arch == "x64" else header),
                "stream.c": "#define H5_STREAM_EDITION " + number + "\n" + sources["vertex_stream_native.c"],
                "index.c": "#define H5_INDEX_EDITION " + number + "\n" + sources["index_native.c"]}
        for n, t in text.items():
            (out / n).write_text(t, encoding="utf-8", newline="\n")
        return out

    def run_probe(self, out, *args):
        env, linker = environment("x64")
        flags = [CLANG, "/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS", "/clang:--target=x86_64-pc-windows-msvc",
                 "/clang:-fno-strict-aliasing", "/clang:-fwrapv", "/clang:-ffp-contract=off"]
        for name in ("probe", "stream", "index"):
            command([*flags, "/c", name + ".c", "/Fo" + name + ".obj"], out, env)
        command([linker, "/nologo", "probe.obj", "stream.obj", "index.obj", "/OUT:probe.exe", "/STACK:4194304"], out, env)
        return subprocess.run([str(out / "probe.exe"), *map(str, args)], cwd=out, env=env, text=True, capture_output=True, timeout=1800,
                              creationflags=subprocess.CREATE_NO_WINDOW)

    def test_all_editions(self):
        cases = int(os.environ.get("STREAM_INDEX_CASES", "10000"))
        for edition in EDITIONS:
            with self.subTest(edition=edition):
                done = self.run_probe(self.files(edition, ""), cases)
                self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
                print(edition + ": " + done.stdout.strip())

    def test_markers(self):
        out = self.files("toe", "-markers")
        for name in ("index-warmup-original", "stream-prefetch-original", "stream-vertices-original"):
            (out / name).write_text("1")
            done = self.run_probe(out, 3000)
            self.assertEqual(done.returncode, 0, name + done.stdout + done.stderr)

    def test_broken_variants(self):
        for name, change in {
                "warmup-step": ("index_native.c", "eax = (eax - 1u) % 16u + 1u;", "eax = eax % 16u + 1u;"),
                "warmup-last": ("index_native.c", "eax = (eax - 1u) % 16u + 1u;", "eax = eax % 16u;"),
                "block-last": ("index_native.c", "last=wide[7];", ""),
                "block-order": ("index_native.c", "wide[2*k+1]=__builtin_convertvector(__builtin_shufflevector(h[k],h[k],4,5,6,7)", "wide[2*k+1]=__builtin_convertvector(__builtin_shufflevector(h[k],h[k],4,5,7,6)"),
                "overlap": ("index_native.c", "(h5_src_end <= edi || h5_dst_end <= esi) &&", ""),
                "stream-colour": ("vertex_stream_native.c", "c1 = (c1 & 0x00FFFFFFu) | ((uint32_t)a1[selected] << 24);", "c1 = (c1 & 0x00FFFFFFu) | ((uint32_t)a0[selected] << 24);", "stream-vertices-original"),
                "vertices-alpha": ("vertex_stream_native.c", "(uint32_t)a1[at] << 24", "(uint32_t)a0[at] << 24"),
                "vertices-level": ("vertex_stream_native.c", "(uint32_t)a1[0] << 24", "(uint32_t)a1[1] << 24"),
                "vertices-light": ("vertex_stream_native.c", "half[3] = normal;", ""),
                "vertices-gap": ("vertex_stream_native.c", "stream_vertices(m, middle, n, 0, mode, level, 1);", "stream_vertices(m, middle, n - 1u, 0, mode, level, 1);"),
                "stream-overlap": ("vertex_stream_native.c", "!stream_apart(dst, 32ull * n, reads[r][0], reads[r][1]) ||", "")}.items():
            with self.subTest(broken=name):
                out = self.files("toe", "-" + name, change[:3])
                for marker in change[3:]:
                    (out / marker).write_text("1")
                done = self.run_probe(out, 3000)
                self.assertNotEqual(done.returncode, 0, done.stdout)
                self.assertIn("DIFFERENTIAL FAIL", done.stderr)


if __name__ == "__main__":
    unittest.main()
