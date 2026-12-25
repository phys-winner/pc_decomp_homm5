"""android/host/depth_sort_native.c against the production bodies of the engine's depth sort of transparent meshes
(Tribes of the East 0x0087E480 and 0x008805C0 with the lifted radix pass 0x008800B0, and their twins in 1.6 and 2.1).

The oracle is what tools/build_android.py compiles (override_source). Both run on the same guest memory with random
meshes: ties, tiny and huge values, NaN and infinities, every position of the first index, three x87 control words,
loop counters around the hand-over, overlapping memory. Compared: the callee-saved registers, ESP, EAX/ECX/EDX, all
guest memory but the freed temporaries and the stack below ESP, and every guest call with its stack arguments. Each scene
runs three times, so the kernel also answers from its kept orders (counted), and once more with a changed view.

With HOMM5_SERIAL the same probe runs as an ARM64 program on the device."""
import functools
import json
from pathlib import Path
import subprocess
import sys
import unittest

import android_probe
from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT

HERE = ROOT / "build/tests/depth-sort"
SOURCE = ROOT / "android/host/depth_sort_native.c"
# file and function of the triangles, the order and the radix pass in each engine
BODIES = {"toe": ("0087E480", "008805C0", "008800B0"), "vanilla": ("00BC3CB0", "00BC5BA0", "008C7930"),
          "hof": ("0085F700", "00861860", "008613A0")}
NAMES = ("008791F0", "00879240", "004790D0", "00479120", "008C61D0", "00C69070", "00C695F0", "00F482AC")

EXTRACT = r'''
import json, sys
from pathlib import Path
sys.path.insert(0, str(Path.cwd() / "tools"))
import build_android as builder
from editions import generated_root
builder.configure_edition(sys.argv[2])
builder.PGO_USE = True
builder.OUT = Path(sys.argv[1])
found = {}
for source in sorted((generated_root(sys.argv[2]) / "game-x86").glob("game_*.c")):
    raw = source.read_bytes().replace(b"\r\n", b"\n")
    names = [name for name in sys.argv[3:] if ("\nvoid sub_%s(void) {" % name).encode() in raw]
    if not names:
        continue
    text = builder.override_source(source, local_xmm=True)[0].read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    for name in names:
        start = text.index("void sub_%s(void) {" % name)
        before = text.rfind("\n}\n", 0, start)
        found[name] = (text[before + 3:start] if before >= 0 else "") + text[start:text.index("\n}\n", start) + 3]
print(json.dumps(found))
'''

HOST_SHIM = r'''#include "recomp_types.h"
int void_vm_readable(uint32_t address, uint32_t size);
int void_vm_writable(uint32_t address, uint32_t size);
const char *void_data_dir(void);
void void_log(const char *format, ...);
'''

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
uint16_t g_fpu_cw; uint64_t g_fp_round_mask,g_fp_store_mask;
void (*recomp_yield_hook)(void);
enum { BASE=0x20000000u, SPAN=0x200000u, SP=BASE+0x80000u, POS=BASE+0x100000u, TRI=BASE+0x120000u, MAP=BASE+0x140000u,
       HEAP=BASE+0x160000u, OUTLIST=BASE+0x10000u, VT=BASE+0x90000u, OBJ=BASE+0x91000u, STUBS=0x00700000u };
int void_vm_readable(uint32_t a, uint32_t n){return a>=BASE&&(uint64_t)a+n<=(uint64_t)BASE+SPAN;}
int void_vm_writable(uint32_t a, uint32_t n){return void_vm_readable(a,n);}
static const char *folder=".";
const char *void_data_dir(void){return folder;}
void void_log(const char *f, ...){va_list a;va_start(a,f);vfprintf(stdout,f,a);va_end(a);printf("\n");}
typedef struct {uint32_t kind,a,b;} event;
static event events[2][4096]; static unsigned events_n[2], side, hooks[2];
static void note(uint32_t kind,uint32_t a,uint32_t b){CHECK(events_n[side]<4096);events[side][events_n[side]++]=(event){kind,a,b};}
/* the allocator: a stack of blocks per call depth, garbage inside; freed blocks are given out again, the last first */
static uint32_t heap_top, freed[64], freed_size[64], live[64], live_size[64]; static unsigned freed_n, live_n;
static struct {uint32_t a, n;} ever[256]; static unsigned ever_n;
static void clobber(uint32_t eax){g_eax=eax;g_ecx=0x11112222u;g_edx=0x0F0F0F0Fu;g_flag_k=FK_TEST;g_flag_a=3;g_flag_b=5;g_flag_cf=1;}
void sub_008791F0(void){
    uint32_t n=MEM32(g_esp+4),at=0;note(1,n,0);
    for(unsigned i=freed_n;i--;)if(freed_size[i]==n){at=freed[i];--freed_n;freed[i]=freed[freed_n];freed_size[i]=freed_size[freed_n];break;}
    if(!at){at=heap_top;heap_top+=(n+31u)&~15u;CHECK(heap_top<BASE+SPAN);CHECK(ever_n<256);ever[ever_n].a=at;ever[ever_n++].n=(n+31u)&~15u;}
    CHECK(live_n<64);live[live_n]=at;live_size[live_n++]=n;clobber(n?at:at);g_backedges+=1;g_esp+=4;
}
void sub_00879240(void){
    uint32_t at=MEM32(g_esp+4);note(2,at,0);unsigned i=0;while(i<live_n&&live[i]!=at)++i;CHECK(i<live_n&&freed_n<64);
    freed[freed_n]=at;freed_size[freed_n++]=live_size[i];--live_n;live[i]=live[live_n];live_size[i]=live_size[live_n];clobber(7);g_backedges+=1;g_esp+=4;
}
void sub_004790D0(void){                                                    /* resize(n): ecx the vector */
    uint32_t v=g_ecx,n=MEM32(g_esp+4);note(3,n,MEM32(v));
    if(!MEM32(v)&&n){MEM32(v)=heap_top;ever[ever_n].a=heap_top;ever[ever_n++].n=4*n+16;heap_top+=(4*n+31u)&~15u;MEM32(v+8)=MEM32(v)+4*n;CHECK(live_n<64);live[live_n]=MEM32(v);live_size[live_n++]=4*n;}
    MEM32(v+4)=MEM32(v)+4*n;clobber(1);g_esp+=8;
}
void sub_00479120(void){uint32_t v=g_ecx,at=MEM32(g_esp+4),n=MEM32(g_esp+8);note(4,at,n);MEM32(v+4)=at+6*n;clobber(2);g_esp+=12;}
void sub_008C61D0(void){note(5,g_ecx,MEM32(g_esp+4));clobber(3);g_esp+=8;}
void void_resource_geometry_wait_dispatch(void){note(6,g_ecx,0);clobber(4);g_esp+=4;}
static uint32_t computed;                                                  /* the positions come from the second function */
void sub_00C69070(void){note(7,g_ecx,0);clobber(OBJ+0x800u);g_esp+=4;}
void sub_00C695F0(void){uint32_t v=g_edx;note(8,g_ecx,MEM32(g_esp+4));MEM32(v)=MEM32(OBJ+0x810u);MEM32(v+4)=MEM32(OBJ+0x814u);clobber(5);g_esp+=8;
    CHECK(live_n<64);live[live_n]=MEM32(v);live_size[live_n++]=~0u;}
static void stub_is(void){note(10,g_ecx,0);clobber(MEM32(OBJ+0x820u));g_esp+=4;}
static void stub_update(void){note(11,g_ecx,0);clobber(6);g_esp+=4;}
static void stub_get(void){note(12,g_ecx,0);clobber(OBJ+0x400u);g_esp+=4;}
recomp_func_t void_resolve(uint32_t va){switch(va){case STUBS:return stub_is;case STUBS+16:return stub_update;case STUBS+32:return stub_get;}CHECK(!"address");return 0;}
void sub_0087E480(void){CHECK(!"original entry");}
void sub_008805C0(void){CHECK(!"original entry");}
void oracle_triangles(void); void oracle_order(void); void oracle_radix(void);
void void_radix_pass_dispatch(void){oracle_radix();}
void void_depth_triangles_dispatch(void); void void_depth_order_dispatch(void); void void_depth_sort_counts(unsigned*,unsigned*);
static void yield(void){++hooks[side];CHECK(g_backedges<0x10000u);}
static uint32_t rng;
static uint32_t rnd(void){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
static float number(unsigned kind){
    uint32_t r=rnd();
    if(kind==1){float f;uint32_t b=(r&0x807FFFFFu)|((r>>23)%40+107)<<23;memcpy(&f,&b,4);return f;}
    if(kind==2&&r%97==0){static const uint32_t odd[]={0x7F800000u,0xFF800000u,0x7FC00001u,0xFFC12345u,1u,0x80000001u,0x7F7FFFFFu,0x80000000u};float f;memcpy(&f,odd+rnd()%8,4);return f;}
    return (float)((int)(r%4001)-2000)*(kind==3?0.25f:0.00731f);
}
typedef struct {unsigned vertices,count,span,kind,shape;uint32_t seed,counter,view;int hook;} scene;
static void prepare(const scene *s){
    memset((void*)(uintptr_t)ADDR(BASE),0xA5,SPAN);rng=s->seed|1u;heap_top=HEAP;freed_n=live_n=ever_n=0;events_n[side]=0;
    for(unsigned i=0;i<3*s->vertices;++i){float f=number(s->kind);memcpy((void*)(uintptr_t)ADDR(POS+4*i),&f,4);}
    uint32_t base=rnd()%5?rnd()%3000:0;
    for(unsigned i=0;i<s->span;++i)MEM16(MAP+2*i)=(uint16_t)(rnd()%s->vertices);
    for(unsigned i=0;i<3*s->count;++i)MEM16(TRI+2*i)=(uint16_t)(base+rnd()%s->span);
    uint32_t m=BASE+0x8000u,object=OBJ,mesh=OBJ+0x400u,inner=OBJ+0x500u,extra=OBJ+0x600u,piece=OBJ+0x700u,list=OBJ+0x780u,table=OBJ+0x7C0u;
    rng^=s->view*0x9E3779B1u;rng|=1u;for(unsigned i=0;i<16;++i){float f=number(s->kind==2?0:s->kind);memcpy((void*)(uintptr_t)ADDR(m+4*i),&f,4);}
    if(s->kind==2&&s->view==3){MEM32(m+0x34)=0x7F800000u;}
    MEM32(VT+0x1C)=STUBS;MEM32(VT+0x20)=STUBS+16;MEM32(VT+0x2C)=STUBS+32;
    MEM32(object)=VT;MEM32(object+4)=(s->shape&4)?0:5;MEM32(object+0xC)=(s->shape&8)?77:3;MEM32(object+0x10)=9;
    MEM32(mesh)=VT;MEM32(mesh+4)=(s->shape&16)?0:4;MEM32(mesh+0xC)=(s->shape&32)?77:2;MEM32(mesh+0x10)=1;MEM32(mesh+0x14)=table;
    MEM32(table+4)=inner;MEM32(inner+0x1C)=extra;MEM32(extra)=VT;MEM32(extra+0x14)=BASE+0x9000u;MEM32(BASE+0x9004u)=0x80000000u;
    MEM32(BASE+0x9030u)=MAP-0u;MEM32(OBJ+0x820u)=s->shape&1;
    MEM32(list)=POS;MEM32(list+4)=POS+12*s->vertices;
    if(s->shape&2){MEM32(OBJ+0x800u)=MEM32(OBJ+0x804u)=0;MEM32(OBJ+0x810u)=POS;MEM32(OBJ+0x814u)=POS+12*s->vertices;}
    else{MEM32(OBJ+0x800u)=POS;MEM32(OBJ+0x804u)=POS+12*s->vertices;}
    MEM32(piece)=TRI;MEM32(piece+4)=s->count;MEM32(piece+8)=0;MEM32(piece+0xC)=base;
    uint32_t before=(s->shape&64)?s->count+3:0;                             /* the target list is longer at first */
    MEM32(OBJ+0x7F0u)=OUTLIST;MEM32(OBJ+0x7F4u)=OUTLIST+6*before;MEM32(OBJ+0x7F8u)=OUTLIST+0x8000u;
    uint32_t p=SP;MEM32(p)=RECOMP_RETADDR;MEM32(p+4)=OBJ+0x7F0u;MEM32(p+8)=m;MEM32(p+12)=object;MEM32(p+16)=1;MEM32(p+20)=piece;
    if(s->shape&128){MEM32(BASE+0x9030u)=HEAP;for(unsigned i=0;i<s->span;++i)MEM16(HEAP+2*i)=(uint16_t)(rnd()%s->vertices);} /* the map lies where the allocator gives: overlap */
    g_eax=0xEE112233u;g_ecx=0x55u;g_edx=0x66u;g_ebx=0x1234u;g_esp=SP;g_esi=0x5678u;g_edi=0x9ABCu;g_ebp=0xDEF0u;
    g_flag_k=FK_CMP;g_flag_a=5;g_flag_b=7;g_flag_cf=1;g_cur_func=0;g_backedges=s->counter;recomp_yield_hook=s->hook?yield:NULL;hooks[side]=0;
}
static uint8_t expected[SPAN]; static unsigned fails;
static int temporary(uint32_t a){if(a<SP&&a>=SP-0x1000u)return 1;for(unsigned i=0;i<ever_n;++i)if(a>=ever[i].a&&a-ever[i].a<ever[i].n)return 1;return 0;}
static int compare(const scene *s,const char *what){
    uint32_t r[2][8],c[2];int bad=0;
    for(side=0;side<2;++side){
        prepare(s);if(side)void_depth_triangles_dispatch();else oracle_triangles();
        uint32_t v[]={g_eax,g_ecx,g_edx,g_ebx,g_esp,g_esi,g_edi,g_ebp};memcpy(r[side],v,sizeof v);c[side]=g_backedges;
        if(!side)memcpy(expected,(void*)(uintptr_t)ADDR(BASE),SPAN);
    }
    side=1;
    if(memcmp(r[0],r[1],sizeof r[0]))bad=1;
    if(events_n[0]!=events_n[1]||memcmp(events[0],events[1],events_n[0]*sizeof(event)))bad|=2;
    if((!hooks[0]&&!hooks[1]&&c[0]!=c[1])||(hooks[0]&&!hooks[1]&&c[1]>=0x10000u)||(!hooks[0]&&hooks[1]))bad|=4;
    const uint8_t *now=(const uint8_t*)(uintptr_t)ADDR(BASE);uint32_t where=0;
    for(uint32_t i=0;i<SPAN;++i)if(now[i]!=expected[i]&&!temporary(BASE+i)){bad|=8;where=BASE+i;break;}
    if(bad&&fails++<6)fprintf(stderr,"DIFFERENTIAL FAIL %s bits %d seed %u n %u t %u span %u kind %u shape %u view %u counter %u/%u/%u hooks %u/%u events %u/%u at %08x eax %x/%x ecx %x/%x edx %x/%x\n",
        what,bad,s->seed,s->vertices,s->count,s->span,s->kind,s->shape,s->view,s->counter,c[0],c[1],hooks[0],hooks[1],events_n[0],events_n[1],where,r[0][0],r[1][0],r[0][1],r[1][1],r[0][2],r[1][2]);
    return bad;
}
/* the order alone, with keys of any bits */
static int compare_order(unsigned n,uint32_t seed,unsigned kind,uint32_t counter,int hook){
    uint32_t r[2][8],c[2];int bad=0;
    for(side=0;side<2;++side){
        memset((void*)(uintptr_t)ADDR(BASE),0xA5,SPAN);rng=seed|1u;heap_top=HEAP;freed_n=live_n=ever_n=0;events_n[side]=0;hooks[side]=0;
        for(unsigned i=0;i<n;++i){uint32_t k=rnd();if(kind==1)k=(k&3u)<<30|(k>>8&3u)<<12;if(kind==2)k&=0xFFu;if(kind==3)k=0x3F800000u+(k&0xFFFFu);MEM32(POS+4*i)=k;}
        MEM32(OBJ)=TRI;MEM32(OBJ+4)=TRI;MEM32(OBJ+8)=TRI+4*n;MEM32(SP)=RECOMP_RETADDR;MEM32(SP+4)=OBJ;
        g_eax=1;g_ecx=POS;g_edx=n;g_ebx=2;g_esp=SP;g_esi=3;g_edi=4;g_ebp=5;g_backedges=counter;recomp_yield_hook=hook?yield:NULL;
        if(side)void_depth_order_dispatch();else oracle_order();
        uint32_t v[]={g_eax,g_ecx,g_edx,g_ebx,g_esp,g_esi,g_edi,g_ebp};memcpy(r[side],v,sizeof v);c[side]=g_backedges;
        if(!side)memcpy(expected,(void*)(uintptr_t)ADDR(BASE),SPAN);
    }
    side=1;if(memcmp(r[0],r[1],sizeof r[0]))bad=1;
    if(events_n[0]!=events_n[1]||memcmp(events[0],events[1],events_n[0]*sizeof(event)))bad|=2;
    if((!hooks[0]&&!hooks[1]&&c[0]!=c[1])||(!hooks[0]&&hooks[1]))bad|=4;
    const uint8_t *now=(const uint8_t*)(uintptr_t)ADDR(BASE);
    for(uint32_t i=0;i<SPAN;++i)if(now[i]!=expected[i]&&!temporary(BASE+i)){bad|=8;break;}
    if(bad&&fails++<6)fprintf(stderr,"DIFFERENTIAL FAIL order bits %d n %u seed %u kind %u counter %u/%u/%u\n",bad,n,seed,kind,counter,c[0],c[1]);
    return bad;
}
int main(int argc,char **argv){
    if(argc>1)folder=argv[1];
#ifdef _WIN32
    CHECK(VirtualAlloc((void*)(uintptr_t)BASE,SPAN,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE)==(void*)(uintptr_t)BASE);
    CHECK(VirtualAlloc((void*)(uintptr_t)(FRAME_STAMP&~0xFFFFu),0x20000u,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE));
#else
    CHECK(mmap(GPTR(BASE),SPAN,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0)==GPTR(BASE));
    CHECK(mmap(GPTR(FRAME_STAMP&~0xFFFFu),0x20000u,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0)!=MAP_FAILED);
#endif
    MEM32(FRAME_STAMP)=77u;
    static const uint16_t words[]={0x0C7F,0x027F,0x0E7F,0x007F};           /* the game's; double; double cut; single to nearest */
    unsigned cases=0,crossed=0,least=0,reused=0,sorted=0,natives[4]={0};
    for(unsigned w=0;w<4;++w){
        g_fpu_cw=words[w];fp_cw_masks(g_fpu_cw);
        for(unsigned k=0;k<ROUNDS;++k){
            rng=(w*65537u+k+1u)*0x9E3779B1u|1u;
            scene s={.vertices=1+rnd()%(k%5?90:900),.seed=k*31u+w+1u,.kind=k%4,.shape=rnd()&127u,.hook=k%3!=0};
            s.count=k%17==0?k%5:1+rnd()%(k%7?120:1900);s.span=1+rnd()%(s.vertices*2);
            if(k%29==0)s.shape|=128u;
            const uint32_t total=s.vertices+s.count*9u+768u;
            s.counter=k%3==1&&total<0xFF00u?0x10000u-total+(rnd()%41)-20u:rnd()%0x8000u;
            for(unsigned again=0;again<3;++again){s.view=0;fails&&fails>40?exit(1):0;compare(&s,"scene");++cases;crossed+=hooks[0]!=0;least+=hooks[0]==0&&s.hook;}
            s.view=1+k%3;compare(&s,"view");++cases;
            unsigned a,b;void_depth_sort_counts(&a,&b);reused+=a;sorted+=b;natives[w]+=a+b;
        }
    }
    for(unsigned n=0;n<70;++n)for(unsigned kind=0;kind<4;++kind)for(unsigned again=0;again<3;++again){compare_order(n,n+1000u*kind+7u,kind,(n*977u)&0xFFFFu,n&1);++cases;}
    for(unsigned n=1000;n<16000;n+=2777)for(unsigned kind=0;kind<4;++kind)for(unsigned again=0;again<3;++again){compare_order(n,n+kind,kind,n,n&1);++cases;}
    unsigned a,b;void_depth_sort_counts(&a,&b);
    if(fails)return 1;
    printf("PASS %u cases, %u with a hand-over, orders %u reused %u sorted natively; by control word %u %u %u %u; alone %u reused %u sorted\n",cases,crossed,reused,sorted,natives[0],natives[1],natives[2],natives[3],a,b);
    return 0;
}
'''


def addresses(edition):
    if edition == "toe":
        return {name: name for name in NAMES + BODIES["toe"][:2]}
    sys.path.insert(0, str(ROOT / "tools"))
    from port_patches import load_contract
    table = load_contract(edition)["addresses"]
    return {name: table[name] for name in NAMES + BODIES["toe"][:2]}


@functools.lru_cache(maxsize=None)
def production_bodies(edition):
    out = HERE / ("bodies-" + edition)
    result = subprocess.run([sys.executable, "-X", "utf8", "-c", EXTRACT, str(out / "prepared"), edition, *BODIES[edition]],
                            cwd=ROOT, capture_output=True, text=True, timeout=600, creationflags=0x08000000 if sys.platform == "win32" else 0)
    if result.returncode:
        raise AssertionError(result.stdout + result.stderr)
    return json.loads(result.stdout)


def kernel_source(mutant, edition, out):
    source = SOURCE
    if edition != "toe":
        sys.path.insert(0, str(ROOT / "tools"))
        from port_patches import adapt_host_source
        source, _ = adapt_host_source(SOURCE, out, edition)
    text = source.read_text(encoding="utf-8")
    for old, new in mutant or ():
        assert text.count(old) == 1, old
        text = text.replace(old, new, 1)
    return text


def write(out, edition, mutant, pc=True):
    out.mkdir(parents=True, exist_ok=True)
    bodies, table = production_bodies(edition), addresses(edition)
    triangles, order, radix = BODIES[edition]
    # the radix pass keeps its loop counter in a local: the macros go back to the global one after it
    plain = ("#undef RECOMP_BACKEDGE_COUNTER\n#undef RECOMP_BACKEDGE_OUT\n#undef RECOMP_BACKEDGE_IN\n"
             "#define RECOMP_BACKEDGE_COUNTER g_backedges\n#define RECOMP_BACKEDGE_OUT() ((void)0)\n"
             "#define RECOMP_BACKEDGE_IN() ((void)0)\n")
    oracle = plain.join(bodies[name] for name in (radix, order, triangles))
    for name, new in ((radix, "oracle_radix"), (order, "oracle_order"), (triangles, "oracle_triangles")):
        oracle = oracle.replace("sub_" + name, new)
    # the production text calls the routed kernels: here they are the oracle's own
    for name, new in (("void_radix_pass_dispatch", "oracle_radix"), ("void_depth_order_dispatch", "oracle_order")):
        oracle = oracle.replace(name, new)
    probe = PROBE
    for toe, mapped in table.items():
        probe = probe.replace("sub_" + toe, "sub_" + mapped)
    declare = "".join("void sub_%s(void);\n" % table[name] for name in NAMES[:-1])
    header = (ROOT / "android/runtime/recomp_types.h").read_text(encoding="utf-8")
    files = {
        "recomp_types.h": pc_header(header) if pc else header,
        "host.h": HOST_SHIM,
        "native_mode.h": (ROOT / "android/host/native_mode.h").read_text(encoding="utf-8"),
        "oracle.c": '#include "recomp_types.h"\n' + declare +
                    "void oracle_radix(void);\nvoid oracle_order(void);\nvoid void_resource_geometry_wait_dispatch(void);\n" + oracle,
        "kernel.c": kernel_source(mutant, edition, out),
        "probe.c": "#define FRAME_STAMP 0x%su\n" % table["00F482AC"] + probe,
    }
    for name, text in files.items():
        (out / name).write_text(text, encoding="utf-8")


def run(out, mutant=None, edition="toe", rounds=700, marker=None):
    write(out, edition, mutant)
    env, linker = environment("x86")
    flags = [CLANG, "/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS", "/clang:--target=i686-pc-windows-msvc",
             "/clang:-fno-strict-aliasing", "/clang:-fwrapv", "/clang:-ffp-contract=off", "/clang:-msse2", "/DVOID_GUEST_BASE=0",
             "/DRECOMP_X87_WINDOW", "/DROUNDS=%d" % rounds, "/I", str(ROOT / "android/runtime")]
    for name in ("oracle", "kernel"):
        command([*flags, "/DRECOMP_GENERATED_CODE", "/DRECOMP_LOCAL_REGS", "/DRECOMP_PLAIN_MEMORY", "/c", name + ".c",
                 "/Fo" + name + ".obj"], out, env)
    command([*flags, "/c", "probe.c", "/Foprobe.obj"], out, env)
    command([linker, "/nologo", "probe.obj", "oracle.obj", "kernel.obj", "/OUT:probe.exe", "/BASE:0x70000000",
             "/DYNAMICBASE:NO", "/FIXED", "/STACK:4194304"], out, env)
    folder = out / "data"
    folder.mkdir(exist_ok=True)
    for name in ("depth-sort-original", "depth-order-no-reuse"):
        (folder / name).write_text("1" if name == marker else "0")
    return command([out / "probe.exe", folder], out, env, check=False)


def run_arm64(out, edition, rounds=250):
    write(out, edition, None, pc=False)
    flags = [android_probe.CLANG, "--target=aarch64-linux-android30", "-std=gnu11", "-O2", "-w", "-fno-strict-aliasing", "-fwrapv",
             "-ffp-contract=off", "-fno-math-errno", "-DRECOMP_X87_WINDOW", "-DROUNDS=%d" % rounds, "-I", str(ROOT / "android/runtime")]
    for name in ("oracle", "kernel"):
        command([*flags, "-DRECOMP_GENERATED_CODE", "-DRECOMP_LOCAL_REGS", "-DRECOMP_PLAIN_MEMORY", "-c", name + ".c", "-o", name + ".o"], out, None)
    command([*flags, "-static", "probe.c", "oracle.o", "kernel.o", "-lm", "-o", "probe"], out, None)
    return android_probe.run_probe(out / "probe", ("/data/local/tmp",), timeout=280)


class DepthSortTest(unittest.TestCase):
    def test_three_engines_on_the_device(self):
        android_probe.require_serial()
        for edition in BODIES:
            with self.subTest(edition=edition):
                result = run_arm64(HERE / ("arm64-" + edition), edition)
                self.assertEqual(result.returncode, 0, result.stdout[-2000:] + result.stderr[-3000:])
                line = next(x for x in result.stdout.splitlines() if x.startswith("PASS"))
                words = line.split()
                self.assertGreater(int(words[words.index("orders") + 1]), 300, line)
                print(edition, "arm64", line)

    def test_three_engines(self):
        for edition in BODIES:
            with self.subTest(edition=edition):
                result = run(HERE / ("exact-" + edition), edition=edition)
                self.assertEqual(result.returncode, 0, result.stdout[-2000:] + result.stderr[-3000:])
                line = next(x for x in result.stdout.splitlines() if x.startswith("PASS"))
                words = line.split()
                self.assertGreater(int(words[words.index("orders") + 1]), 1000, line)
                print(edition, line)

    def test_no_reuse_switch(self):
        result = run(HERE / "no-reuse", marker="depth-order-no-reuse")
        self.assertEqual(result.returncode, 0, result.stdout[-2000:] + result.stderr[-3000:])
        self.assertIn("orders 0 reused", result.stdout)

    def test_mutants_are_rejected(self):
        mutants = {
            "precision": [("ds_d2 sum = ds_cut(y * m[1], pc);", "ds_d2 sum = y * m[1];")],
            "order-of-sum": [("sum = ds_cut(sum + ds_cut(z * m[2], pc), pc);\n    sum = ds_cut(sum + ds_cut(x * m[0], pc), pc);",
                              "sum = ds_cut(sum + ds_cut(x * m[0], pc), pc);\n    sum = ds_cut(sum + ds_cut(z * m[2], pc), pc);")],
            "corner": [("b = {DS_AT(1), DS_AT(4), DS_AT(7), DS_AT(10)};\n        const ds_f4 a = {DS_AT(0)",
                        "b = {DS_AT(0), DS_AT(4), DS_AT(7), DS_AT(10)};\n        const ds_f4 a = {DS_AT(1)")],
            "stable-pass": [("for (uint32_t i = count; i-- > 0;) { const uint32_t v = a[i];", "for (uint32_t i = 0; i < count; ++i) { const uint32_t v = a[i];")],
            "negative-order": [("for (int c = 255; c >= 128; --c)", "for (int c = 128; c < 256; ++c)")],
            "stale-order": [("slot->kept && !memcmp(slot->keys, key, bytes)", "slot->kept")],
            "last-triangle": [("memcpy(out, in + 6u * (size_t)o[0], 6);", "memcpy(out, in + 6u * (size_t)o[0], 8);")],
            "counter": [("DS_PASSED(7u * edi + 768u);", "DS_PASSED(7u * edi);")],
            "allocator": [("pass < 3; ++pass", "pass < 2; ++pass")],
        }
        # keys with one fingerprint and other bits: the fingerprint looks at 8 keys
        for name, mutant in mutants.items():
            with self.subTest(mutant=name):
                if name == "stale-order":
                    mutant = mutant + [("key[(uint64_t)(count - 1u) * k / 7u]", "(key[0] & 0u)")]
                result = run(HERE / ("mutant-" + name), mutant, rounds=250)
                self.assertNotEqual(result.returncode, 0, name + "\n" + result.stdout[-500:])
                self.assertIn("DIFFERENTIAL FAIL", result.stderr)


if __name__ == "__main__":
    unittest.main()
