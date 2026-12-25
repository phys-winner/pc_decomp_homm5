"""The battle's move highlight (android/host/shade_native.c) versus each edition's production bodies.

The oracle is 0055BA00 with every guest function under it (the reach test, the occupancy and path
grids, the flood, the trace back), as tools/build_android.py compiles them; the native code calls the
same bodies for its one set of grids. Only the virtual methods of the arena, the armies, the units and
the obstacles are models, over random arenas: any size, units of 1..3 cells, flying and immobile ones,
dead or hidden ones, moats, fixed obstacles, the placing phase on both edges, a unit standing on a
blocked cell or outside, a tint grid larger than the arena. Compared after every call: the tint grid
and all objects byte for byte, ESP and the callee-saved registers, the heap (nothing leaked, no double
free), and the distinct virtual calls with their arguments in the order of their first use.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import unittest

from test_mmx_packed import CLANG, command, environment, pc_header
from test_static_tls import ROOT

sys.path.insert(0, str(ROOT / "tools"))
from editions import generated_root

HERE = Path(os.environ.get("SHADE_TEST_OUTPUT", ROOT / "build/tests/shade-native"))
SOURCE = Path(os.environ.get("SHADE_NATIVE_SOURCE", ROOT / "android/host/shade_native.c"))

# 1.6 and 2.1: the same functions by their instruction streams; slots of the virtual tables differ.
ADDRESSES = {
    "toe": {},
    "vanilla": {"0055BA00": "0052F330", "00B3F260": "0083DA80", "00C52CC0": "008FDBB0", "00B5F0D0": "00922E80",
                "00AF1C60": "00824ED0", "00879240": "00C00360"},
    "hof": {"0055BA00": "00544180", "00B3F260": "00A71430", "00C52CC0": "00ABA2F0", "00B5F0D0": "009A7F20",
            "00AF1C60": "00BC1120", "00879240": "00A99C10"},
}
# The bodies under 0055BA00 (without malloc, free and the flood's dead debug dump).
UNITS = {
    "toe": {"game_0015.c": "00433DD0", "game_0038.c": "0045C100", "game_0065.c": "004B3C70 004B26B0 004B24D0",
        "game_0091.c": "004F8260", "game_0123.c": "0055BA00", "game_0346.c": "0085B200", "game_0347.c": "0085B370",
        "game_0353.c": "00876820 00876F10 00876F40", "game_0370.c": "008ACD90", "game_0479.c": "00A30EF0",
        "game_0495.c": "00A6AF10", "game_0501.c": "00A77EE0", "game_0540.c": "00AF1C60",
        "game_0567.c": "00B3F260 00B3F120 00B3CE00 00B3EFB0 00B3CF30", "game_0575.c": "00B597F0",
        "game_0577.c": "00B5F0D0 00B5ED00 00B5EBD0 00B5F4B0 00B5F450 00B5F3F0 00B5F5C0 00B5F760 00B5F3A0 00B60180 00B5F5D0 00B5F650",
        "game_0650.c": "00C53160 00C52C50 00C52CC0"},
    "vanilla": {"game_0006.c": "00411B60", "game_0019.c": "00436670 004367C0", "game_0028.c": "00451A40 004513A0",
        "game_0040.c": "00463230", "game_0041.c": "004661D0", "game_0069.c": "004AECA0 004AEB70",
        "game_0108.c": "0052F330", "game_0291.c": "0077B660", "game_0344.c": "00824ED0",
        "game_0350.c": "0083B8D0 0083B9F0", "game_0351.c": "0083DA80 0083D910",
        "game_0378.c": "0088D3A0 0088D200 0088CF00 0088DD00 0088D210 0088D030",
        "game_0406.c": "008FE020 008FDB40 008FDBB0",
        "game_0419.c": "00922E80 00922AB0 00922980 00923260 00923200 009231A0 00923150", "game_0450.c": "009947D0",
        "game_0545.c": "00AC8EE0"},
    "hof": {"game_0028.c": "00453C20 00453BD0", "game_0036.c": "00468C30 00469100", "game_0104.c": "005356C0",
        "game_0110.c": "00544180", "game_0351.c": "00843510", "game_0355.c": "0084B380", "game_0371.c": "0088DCB0",
        "game_0381.c": "008A4540",
        "game_0464.c": "009A7F20 009A7B50 009A7A20 009A83A0 009A8340 009A82E0 009A81F0 009A8220 009A8290",
        "game_0481.c": "009DB440", "game_0514.c": "00A4DA10", "game_0521.c": "00A6C210 00A6C5C0",
        "game_0522.c": "00A71430 00A702F0 00A712C0 00A70420", "game_0531.c": "00A8B4A0 00A8B300 00A8BE00 00A8B310",
        "game_0545.c": "00ABA800 00ABA280 00ABA2F0", "game_0628.c": "00BC1120", "game_0633.c": "00BD2730"},
}
DILATE = {"toe": "00B3EFB0", "vanilla": "0083D910", "hof": "00A712C0"}
MALLOC = {"toe": "008791F0", "vanilla": "00C00310", "hof": "00A99BC0"}
DUMP = {"toe": "00B5EEE0", "vanilla": "00922C90", "hof": "009A7D30"}
DIRECTIONS = {"toe": 0xF757C8, "vanilla": 0xF25578, "hof": 0xEFA9A0}

# Virtual slots -> model and stack bytes it pops. G_*: a field of the object.
UNIT_SLOTS = {
    "toe": "0:G_TYPE 8:G_ARENA c:G_ARMY 18:G_SIDE 40:POSITION 44:G_SIZE 48:G_RANGE 4c:G_STATE 5c:G_FLAG 84:G_VALUE "
           "c4:CELLS c8:MARK 190:G_FLYING",
    "vanilla": "0:G_TYPE 8:G_ARENA c:G_ARMY 3c:POSITION 40:G_SIZE 44:G_RANGE c0:G_SHOWN 54:G_FLAG 7c:G_VALUE ac:CELLS "
               "b0:MARK 164:G_FLYING",
    "hof": "28:G_TYPE 2c:G_ARENA 30:G_ARMY 70:POSITION 6c:G_SIZE 168:G_RANGE 148:G_SHOWN 11c:G_VALUE 90:G_FLAG4 "
           "7c:CELLS 80:MARK 14c:G_FLYING"}
ARENA_SLOTS = {"toe": "18:G_TERRAIN 44:SIZES 84:ARMY b8:G_PLACING", "vanilla": "40:SIZES 84:FIXED 8c:MOATS b4:ARMY e8:G_PLACING",
               "hof": "18:G_TERRAIN 44:SIZES 84:ARMY b4:G_PLACING"}
ARMY_SLOTS = {"toe": "68:LIST ac:G_FLAG", "vanilla": "64:LIST a8:G_FLAG", "hof": "68:LIST ac:G_FLAG"}
MOAT_SLOTS = {"toe": "0:G_TYPE 14:MOAT 18:G_FLAG8", "vanilla": "", "hof": ""}

EXTRACT = r'''
import json, sys
from pathlib import Path
sys.path.insert(0, str(Path.cwd() / "tools"))
import build_android as builder
from editions import generated_root
spec = json.load(sys.stdin)
result = {}
for edition, units in spec["units"].items():
    builder.configure_edition(edition)
    builder.PGO_USE = True
    builder.OUT = Path(spec["output"]) / edition
    for unit, addresses in units.items():
        prepared, _ = builder.override_source(generated_root(edition) / "game-x86" / unit, local_xmm=True)
        text = prepared.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
        for address in addresses.split():
            start = text.index("void sub_" + address + "(void) {")
            end = text.index("\n}\n", start) + 3
            while text.startswith("#", end):
                end = text.index("\n", end) + 1
            result[edition + ":" + address] = text[start:end]
print(json.dumps(result))
'''


def generated_digest():
    digest = hashlib.sha256()
    for edition, units in UNITS.items():
        for unit in sorted(units):
            digest.update((generated_root(edition) / "game-x86" / unit).read_bytes())
    for path in ("tools/build_android.py", "tools/protocol_transform.py", "tools/native_routes.py", "tools/x87_locals.py",
                 "android/runtime/recomp_types.h"):
        digest.update((ROOT / path).read_bytes())
    return digest.hexdigest()


def production_bodies():
    cache = HERE / "production.json"
    spec = {"units": UNITS, "output": str(HERE / "prepared")}
    key = hashlib.sha256(json.dumps(spec, sort_keys=True).encode()).hexdigest() + generated_digest()
    if cache.is_file():
        stored = json.loads(cache.read_text(encoding="utf-8"))
        if stored.get("key") == key:
            return stored["bodies"]
    HERE.mkdir(parents=True, exist_ok=True)
    done = subprocess.run([sys.executable, "-X", "utf8", "-B", "-c", EXTRACT], cwd=ROOT, input=json.dumps(spec),
                          capture_output=True, text=True, encoding="utf-8", timeout=1800,
                          creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    if done.returncode:
        raise AssertionError(done.stdout + done.stderr)
    bodies = json.loads(done.stdout)
    cache.write_text(json.dumps({"key": key, "bodies": bodies}), encoding="utf-8")
    return bodies


def image_words(edition, address, count):
    """Constant words of the edition's own executable."""
    data = (generated_root(edition) / "input/H5_Game.exe").read_bytes()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    sections, optional = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
    base = struct.unpack_from("<I", data, pe + 52)[0]
    for i in range(sections):
        va, size, offset = struct.unpack_from("<III", data, pe + 24 + optional + 40 * i + 12)
        if base + va <= address < base + va + size:
            return struct.unpack_from("<%dI" % count, data, offset + address - base - va)
    raise AssertionError("no section holds %08X" % address)


def slots(text):
    return "".join("{0x%s,%s}," % tuple(item.split(":")) for item in text.split()) + "{0,0}"


HARNESS = r'''
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
uint8_t memory[0x2000000 + 16];
#define VOID_GUEST_BASE ((uintptr_t)memory)
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#define RECOMP_PLAIN_MEMORY
#define RECOMP_X87_WINDOW
#include "recomp_types.h"
#include "names.h"
#ifndef RECOMP_ENTER_SIZE
#define RECOMP_ENTER_SIZE 1024
#endif
uint32_t g_eax,g_ecx,g_edx,g_ebx,g_esp,g_ebp,g_esi,g_edi;
uint32_t g_flag_k,g_flag_a,g_flag_b,g_flag_cf,g_backedges,g_cur_func;
uint32_t g_enter_trace[RECOMP_ENTER_SIZE],g_enter_idx;
uint64_t g_mm[8];
xmm_t g_xmm[8];uint32_t g_mxcsr;
double g_st_win[RECOMP_X87_SLOTS];
int64_t g_st_i64_win[RECOMP_X87_SLOTS];int g_fp_sp;
int g_fp_top,void_fpu_cmp;
uint16_t g_fpu_cw;uint64_t g_fp_round_mask,g_fp_store_mask;
void (*recomp_yield_hook)(void);
static int noisy,case_number;
const char *void_data_dir(void) {return ".";}
void void_log(const char *format,...) {if(!noisy)return;va_list a;va_start(a,format);vprintf(format,a);va_end(a);putchar('\n');}
uint64_t void_perf_now_ns(void) {static uint64_t now=1;return now+=1000000;}
static _Noreturn void fail(const char *what) {fprintf(stderr,"DIFFERENTIAL FAIL case %d: %s\n",case_number,what);exit(2);}
_Noreturn void void_fatal(const char *format,...) {fail(format);}
void recomp_protocol_violation(uint32_t site,uint32_t target,uint32_t regs){fail("protocol");}
void recomp_x87_violation(uint32_t va,int found,int expected){fail("x87");}
static uint32_t random_state=1;
static uint32_t rnd(void) {random_state^=random_state<<13;random_state^=random_state>>17;random_state^=random_state<<5;return random_state;}
static uint32_t below(uint32_t n) {return (rnd()>>8)%n;}

enum {OBJECTS=0x10000,VT_UNIT=0x10000,VT_ARENA=0x10400,VT_ARMY=0x10800,VT_MOAT=0x10C00,ARENA=0x11000,TERRAIN=0x11400,ARMIES=0x11800,
      VBASE=0x11C00,UNITS=0x12000,MOATS_AT=0x13000,MOAT_LIST=0x13800,MOAT_POINTS=0x13900,FIXED_BITS=0x14000,FIXED_ROWS=0x14800,
      TINT=0x15000,TINT_ROWS=0x15100,TINT_CELLS=0x16000,OBJECTS_END=0x1C000,HEAP=0x40000,HEAP_END=0x1C0000,STACK=0x1F0000,METHODS=0x1F00000};
/* fields of every model object */
enum {F_TYPE=0x20,F_ARENA=0x24,F_ARMY=0x28,F_SIDE=0x2C,F_X=0x30,F_Y=0x34,F_SIZE=0x38,F_RANGE=0x3C,F_STATE=0x40,F_FLAG=0x44,
      F_VALUE=0x48,F_FLYING=0x4C,F_SHOWN=0x50,F_PLACING=0x54,F_TERRAIN=0x58,F_W=0x5C,F_H=0x60};

/* ------------------------------------------------------------- the heap */
static struct {uint32_t at,size;int live;} blocks[8192];static unsigned block_count,live_blocks,heap_salt;static uint32_t heap_top;
static void heap_reset(void) {block_count=live_blocks=0;heap_top=HEAP;}
static uint32_t heap_take(uint32_t size) {
    size=(size+15u)&~15u;if(!size)size=16;
    unsigned i;for(i=0;i<block_count;i++)if(!blocks[i].live&&blocks[i].size==size)break;
    if(i==block_count){
        if(block_count==8192||heap_top+size>HEAP_END)fail("heap full");
        blocks[i].at=heap_top;blocks[i].size=size;heap_top+=size+16;++block_count;
    }
    blocks[i].live=1;++live_blocks;
    ++heap_salt;for(uint32_t k=0;k<size;k+=4)MEM32(blocks[i].at+k)=(heap_salt*2654435761u)^(k*40503u);   /* never the same garbage */
    return blocks[i].at;
}
void MALLOC(void) {g_eax=heap_take(MEM32(g_esp+4));g_ecx=0xBAD1;g_edx=0xBAD2;g_esp+=4;}
void FREE(void) {
    const uint32_t at=MEM32(g_esp+4);
    if(at){
        unsigned i;for(i=0;i<block_count;i++)if(blocks[i].at==at)break;
        if(i==block_count||!blocks[i].live)fail("bad free");
        blocks[i].live=0;--live_blocks;memset(memory+at,0xDD,blocks[i].size);
    }
    g_eax=0xBAD3;g_ecx=0xBAD4;g_edx=0xBAD5;g_esp+=4;
}
void DUMP(void) {fail("the flood's debug dump");}

/* ------------------------------------------------- the virtual methods */
enum {G_TYPE=1,G_ARENA,G_ARMY,G_SIDE,G_SIZE,G_RANGE,G_STATE,G_FLAG,G_VALUE,G_FLYING,G_SHOWN,G_FLAG4,G_FLAG8,G_PLACING,G_TERRAIN,
      POSITION,CELLS,MARK,SIZES,ARMY,LIST,MOAT,FIXED,MOATS,KINDS};
typedef struct call {uint32_t kind,self,extra;} call;
static call first_calls[4096];static unsigned first_count,all_calls;
static void note(uint32_t kind,uint32_t extra) {
    ++all_calls;
    for(unsigned i=0;i<first_count;i++)if(first_calls[i].kind==kind&&first_calls[i].self==g_ecx&&first_calls[i].extra==extra)return;
    if(first_count==4096)fail("too many distinct calls");
    first_calls[first_count++]=(call){kind,g_ecx,extra};
}
static void leave(uint32_t result,uint32_t pops) {g_eax=result;g_ecx=0xBAD6;g_edx=0xBAD7;g_esp+=4+pops;}
static void set_bit(uint32_t grid,int32_t x,int32_t y) {
    if(x<0||y<0||x>=(int32_t)MEM32(grid)||y>=(int32_t)MEM32(grid+16))return;
    MEM8(MEM32(MEM32(grid+8)+4u*(uint32_t)y)+((uint32_t)x>>3))|=(uint8_t)(1u<<(x&7));
}
static int get_bit(uint32_t grid,int32_t x,int32_t y) {
    if(x<0||y<0||x>=(int32_t)MEM32(grid)||y>=(int32_t)MEM32(grid+16))return 0;
    return MEM8(MEM32(MEM32(grid+8)+4u*(uint32_t)y)+((uint32_t)x>>3))>>(x&7)&1;
}
#define ARG(n) MEM32(g_esp+4u*(n))
#define GETTER(name,field,pops) static void m_##name(void){note(name,0);leave(MEM32(g_ecx+field),pops);}
#define BOOL_GETTER(name,field,pops) static void m_##name(void){note(name,0);leave(0x5A5A5A00u|(MEM32(g_ecx+field)&1u),pops);}
GETTER(G_TYPE,F_TYPE,0)GETTER(G_ARENA,F_ARENA,0)GETTER(G_ARMY,F_ARMY,0)GETTER(G_SIDE,F_SIDE,0)GETTER(G_SIZE,F_SIZE,0)
GETTER(G_RANGE,F_RANGE,0)GETTER(G_STATE,F_STATE,0)GETTER(G_VALUE,F_VALUE,0)GETTER(G_TERRAIN,F_TERRAIN,0)
BOOL_GETTER(G_FLAG,F_FLAG,0)BOOL_GETTER(G_FLYING,F_FLYING,0)BOOL_GETTER(G_SHOWN,F_SHOWN,0)BOOL_GETTER(G_PLACING,F_PLACING,0)
BOOL_GETTER(G_FLAG4,F_FLAG,4)BOOL_GETTER(G_FLAG8,F_FLAG,8)
static void m_POSITION(void) {note(POSITION,0);const uint32_t to=ARG(1);MEM32(to)=MEM32(g_ecx+F_X);MEM32(to+4)=MEM32(g_ecx+F_Y);leave(to,4);}
static void m_SIZES(void) {note(SIZES,0);MEM32(ARG(1))=MEM32(g_ecx+F_W);MEM32(ARG(2))=MEM32(g_ecx+F_H);leave(0xBAD8,8);}
static void m_ARMY(void) {note(ARMY,ARG(1));if(ARG(1)>1)fail("army index");leave(ARMIES+0x100u*ARG(1),4);}
static unsigned unit_count,moat_count;
static void m_LIST(void) {
    note(LIST,0);const uint32_t vector=ARG(1);uint32_t n=0,at=0;
    for(unsigned i=0;i<unit_count;i++)n+=MEM32(UNITS+0x100u*i+F_ARMY)==g_ecx;
    if(n){at=heap_take(4*n);n=0;for(unsigned i=0;i<unit_count;i++)if(MEM32(UNITS+0x100u*i+F_ARMY)==g_ecx)MEM32(at+4*n++)=UNITS+0x100u*i;}
    MEM32(vector)=at;MEM32(vector+4)=MEM32(vector+8)=at+4*n;leave(0xBAD9,4);
}
static void m_CELLS(void) {
    note(CELLS,ARG(2));const uint32_t vector=ARG(1);const int32_t size=(int32_t)MEM32(g_ecx+F_SIZE);
    if(size>0){
        uint32_t at=heap_take(8u*(uint32_t)(size*size)),p=at;
        for(int32_t a=0;a<size;a++)for(int32_t b=0;b<size;b++,p+=8){MEM32(p)=MEM32(g_ecx+F_X)-(uint32_t)a;MEM32(p+4)=MEM32(g_ecx+F_Y)-(uint32_t)b;}
        MEM32(vector)=at;MEM32(vector+4)=MEM32(vector+8)=p;
    }
    leave(0xBADA,8);
}
static void m_MARK(void) {
    note(MARK,ARG(2)&0xFFu);const uint32_t grid=ARG(1);const int32_t size=(int32_t)MEM32(g_ecx+F_SIZE),x=(int32_t)MEM32(g_ecx+F_X),y=(int32_t)MEM32(g_ecx+F_Y);
    for(int32_t a=0;a<size;a++)for(int32_t b=0;b<size;b++)set_bit(grid,x-a,y-b);
    if(ARG(2)&0xFFu)set_bit(grid,x+1,y);
    leave(0xBADB,8);
}
static void m_MOAT(void) {note(MOAT,0);set_bit(ARG(1),(int32_t)MEM32(g_ecx+F_X),(int32_t)MEM32(g_ecx+F_Y));leave(0xBADC,4);}
static void m_FIXED(void) {
    note(FIXED,0);const uint32_t from=TERRAIN+0x30;
    for(int32_t y=0;y<(int32_t)MEM32(from+16);y++)for(int32_t x=0;x<(int32_t)MEM32(from);x++)if(get_bit(from,x,y))set_bit(ARG(1),x,y);
    leave(0xBADD,4);
}
static void m_MOATS(void) {
    note(MOATS,0);for(unsigned i=0;i<moat_count;i++){const uint32_t m=MOATS_AT+0x80u*i;if(MEM32(m+F_FLAG)&1)set_bit(ARG(1),(int32_t)MEM32(m+F_X),(int32_t)MEM32(m+F_Y));}
    leave(0xBADE,4);
}
#define M(k) [k]=m_##k
static void (*const methods[KINDS])(void)={M(G_TYPE),M(G_ARENA),M(G_ARMY),M(G_SIDE),M(G_SIZE),M(G_RANGE),M(G_STATE),M(G_FLAG),M(G_VALUE),
    M(G_FLYING),M(G_SHOWN),M(G_FLAG4),M(G_FLAG8),M(G_PLACING),M(G_TERRAIN),M(POSITION),M(CELLS),M(MARK),M(SIZES),M(ARMY),M(LIST),M(MOAT),M(FIXED),M(MOATS)};
recomp_func_t void_resolve(uint32_t va) {
    if(va<=METHODS||va>=METHODS+16*KINDS||(va&15))fail("a call to an unknown address");
    return methods[(va-METHODS)/16];
}
typedef struct slot {uint32_t at,kind;} slot;
static const slot unit_slots[]={UNIT_TABLE},arena_slots[]={ARENA_TABLE},army_slots[]={ARMY_TABLE},moat_slots[]={MOAT_TABLE};
static void table(uint32_t at,const slot *s,unsigned bytes) {
    for(uint32_t i=0;i<bytes;i+=4)MEM32(at+i)=METHODS;            /* unknown: fails */
    for(;s->kind;++s)MEM32(at+s->at)=METHODS+16*s->kind;
}

void void_dilate_grid_dispatch(void);
#include "oracle.h"
static unsigned oracle_calls;
void ENTRY(void) {++oracle_calls;oracle_entry();}
void void_dilate_grid_dispatch(void) {DILATE();}
void void_shade_move(void),void_shade_move_dispatch(void);

/* ----------------------------------------------------------- the scenes */
static struct {unsigned cases,tinted,both,placing,flying,big,moat,blocked,taller,larger,gone;} seen;
static uint32_t tint_w,tint_h;
static void scene(uint32_t seed,int typical) {
    random_state=seed*2654435761u+1u;
    memset(memory+OBJECTS,0,OBJECTS_END-OBJECTS);
    table(VT_UNIT,unit_slots,0x200);table(VT_ARENA,arena_slots,0x200);table(VT_ARMY,army_slots,0x200);table(VT_MOAT,moat_slots,0x40);
    const uint32_t w=typical?14:below(4)?8+below(9):1+below(20),h=typical?12:below(4)?6+below(11):1+below(18);
    tint_w=w;tint_h=h;if(!typical&&!below(5)){tint_w=1+below(20);tint_h=1+below(18);}
    MEM32(ARENA)=VT_ARENA;MEM32(ARENA+F_W)=w;MEM32(ARENA+F_H)=h;MEM32(ARENA+F_TERRAIN)=TERRAIN;MEM32(ARENA+F_PLACING)=!typical&&!below(6);
    for(unsigned i=0;i<2;i++){MEM32(ARMIES+0x100*i)=VT_ARMY;MEM32(ARMIES+0x100*i+F_FLAG)=below(3)!=0;}
    const uint32_t fw=below(8)?w:1+below(w),fh=below(8)?h:1+below(h),stride=(fw+7)/8,density=typical?5:below(3)?below(12):below(40);
    MEM32(TERRAIN+0x30)=fw;MEM32(TERRAIN+0x34)=FIXED_BITS;MEM32(TERRAIN+0x38)=FIXED_ROWS;MEM32(TERRAIN+0x3C)=stride;MEM32(TERRAIN+0x40)=fh;
    for(uint32_t y=0;y<fh;y++)MEM32(FIXED_ROWS+4*y)=FIXED_BITS+y*stride;
    for(uint32_t y=0;y<fh;y++)for(uint32_t x=0;x<fw;x++)if(below(100)<density)set_bit(TERRAIN+0x30,(int32_t)x,(int32_t)y);
    /* moats: objects (3.1), a list of cells (2.1), or the arena's own method (1.6) */
    moat_count=!typical&&below(3)==0?1+below(8):0;uint32_t points=0;
    const uint32_t column=below(w);
    for(unsigned i=0;i<moat_count;i++){
        const uint32_t m=MOATS_AT+0x80*i;
        MEM32(m)=VT_MOAT;MEM32(m+F_TYPE)=TOE?1+below(3):1;MEM32(m+F_FLAG)=below(5)!=0;MEM32(m+F_X)=below(4)?column:below(w);MEM32(m+F_Y)=i<h?i:below(h);
        MEM32(MOAT_LIST+4*i)=m;
        if(MEM32(m+F_FLAG)){MEM32(MOAT_POINTS+8*points)=MEM32(m+F_X);MEM32(MOAT_POINTS+8*points+4)=MEM32(m+F_Y);++points;}
    }
    if(TOE){MEM32(TERRAIN+0x54)=MOAT_LIST;MEM32(TERRAIN+0x58)=MOAT_LIST+4*moat_count;}
    else{MEM32(TERRAIN+0x60)=MOAT_POINTS;MEM32(TERRAIN+0x64)=MOAT_POINTS+8*points;}
    MEM32(VBASE+4)=0x10;
    unit_count=typical?8:2+below(10);
    for(unsigned i=0;i<unit_count;i++){
        static const uint32_t types[]={6,6,6,7,3};
        const uint32_t u=UNITS+0x100*i,army=below(2);
        MEM32(u)=VT_UNIT;MEM32(u+4)=VBASE;MEM32(u+0x18)=1+below(1000);
        MEM32(u+F_TYPE)=types[below(5)];MEM32(u+F_ARENA)=ARENA;MEM32(u+F_ARMY)=ARMIES+0x100*army;MEM32(u+F_SIDE)=0x7000+army;
        MEM32(u+F_SIZE)=typical?1+(i&1):below(3)?1:below(12)?2+(below(4)==0):0;MEM32(u+F_RANGE)=typical?5:below(12)?1+below(9):below(3)-1u;
        MEM32(u+F_STATE)=below(3)?0:below(4);MEM32(u+F_FLAG)=below(2);MEM32(u+F_VALUE)=below(2)*7;MEM32(u+F_FLYING)=!typical&&!below(4);
        MEM32(u+F_SHOWN)=below(4)!=0;
        MEM32(u+F_X)=2+below(w>4?w-4:1);MEM32(u+F_Y)=1+below(h>2?h-2:1);
        if(!typical&&!below(15)){MEM32(u+F_X)=below(w+3)-1u;MEM32(u+F_Y)=below(h+3)-1u;}
        if(!typical&&!below(30))MEM32(u+0x18)|=0x80000000u;             /* its object is gone */
    }
    MEM32(TINT+4)=TINT_ROWS;MEM32(TINT+8)=tint_w;MEM32(TINT+12)=tint_h;
    static const uint32_t colours[]={0,0,0,0,1,6,7,8,UINT32_MAX};
    for(uint32_t i=0;i<0x4000;i+=4)MEM32(TINT_CELLS-0x400+i)=rnd();
    for(uint32_t y=0;y<tint_h;y++){
        MEM32(TINT_ROWS+4*y)=TINT_CELLS+y*tint_w*20;
        for(uint32_t x=0;x<tint_w;x++){const uint32_t c=TINT_CELLS+(y*tint_w+x)*20;MEM32(c)=colours[below(9)];MEM8(c+16)=below(6)?0:(uint8_t)rnd();}
    }
    MEM32(DIRECTIONS)=0;const uint32_t words[]={DIRECTION_WORDS};memcpy(memory+DIRECTIONS,words,sizeof words);
}
static void enter(uint32_t unit,uint32_t side,uint32_t colour) {
    for(uint32_t i=0;i<0x2000;i+=4)MEM32(STACK-0x1FC0+i)=0xCCCC0000u+i;
    g_eax=rnd();g_edx=rnd();g_ecx=TINT;g_ebx=0x111;g_ebp=0x222;g_esi=0x333;g_edi=0x444;g_esp=STACK;g_backedges=0;
    MEM32(STACK)=RECOMP_RETADDR;MEM32(STACK+4)=unit;
    if(TOE){MEM32(STACK+8)=side;MEM32(STACK+12)=colour;}else MEM32(STACK+8)=colour;
}
static uint8_t before[OBJECTS_END-OBJECTS],expected[OBJECTS_END-OBJECTS];
static call expected_calls[4096];
static uint64_t original_calls,native_calls;
static void compare(uint32_t unit,uint32_t side,uint32_t colour) {
    memcpy(before,memory+OBJECTS,sizeof before);
    heap_reset();first_count=all_calls=0;enter(unit,side,colour);ENTRY();
    if(g_esp!=STACK+4+4*ARGUMENTS||live_blocks)fail("the original itself");
    const unsigned count=first_count;original_calls+=all_calls;
    memcpy(expected_calls,first_calls,count*sizeof(call));memcpy(expected,memory+OBJECTS,sizeof expected);
    memcpy(memory+OBJECTS,before,sizeof before);
    heap_reset();first_count=all_calls=0;enter(unit,side,colour);void_shade_move();native_calls+=all_calls;
    if(memcmp(expected,memory+OBJECTS,sizeof expected)){
        for(uint32_t i=0;i<sizeof expected;i++)if(expected[i]!=memory[OBJECTS+i]){fprintf(stderr,"byte %x: %02x, original %02x\n",OBJECTS+i,memory[OBJECTS+i],expected[i]);break;}
        fail("tint grid or objects");
    }
    if(g_esp!=STACK+4+4*ARGUMENTS||g_ebx!=0x111||g_ebp!=0x222||g_esi!=0x333||g_edi!=0x444)fail("registers");
    if(live_blocks)fail("leak");
    if(first_count!=count||memcmp(first_calls,expected_calls,count*sizeof(call))){
        for(unsigned i=0;i<count&&i<first_count;i++)if(memcmp(&first_calls[i],&expected_calls[i],sizeof(call))){
            fprintf(stderr,"call %u: %u/%x/%x, original %u/%x/%x\n",i,first_calls[i].kind,first_calls[i].self,first_calls[i].extra,expected_calls[i].kind,expected_calls[i].self,expected_calls[i].extra);break;}
        fprintf(stderr,"%u distinct calls, original %u\n",first_count,count);fail("virtual calls");
    }
    const int gone=!unit||MEM8(unit+0x1B)&0x80;
    ++seen.cases;seen.tinted+=memcmp(before,expected,sizeof before)!=0;seen.gone+=gone;
    if(gone)return;
    const uint32_t w=MEM32(ARENA+F_W),h=MEM32(ARENA+F_H);
    for(uint32_t i=0;i<tint_w*tint_h;i++)if(MEM32(TINT_CELLS+20*i)==8&&*(uint32_t *)(before+TINT_CELLS-OBJECTS+20*i)!=8){++seen.both;break;}
    seen.placing+=MEM32(ARENA+F_PLACING);seen.flying+=MEM32(unit+F_FLYING);seen.big+=MEM32(unit+F_SIZE)>1;seen.moat+=moat_count!=0;
    seen.blocked+=get_bit(TERRAIN+0x30,(int32_t)MEM32(unit+F_X),(int32_t)MEM32(unit+F_Y))||MEM32(unit+F_X)>=w||MEM32(unit+F_Y)>=h;
    seen.taller+=h>w;seen.larger+=tint_w>w||tint_h>h;
}
static double seconds(void){struct timespec t;timespec_get(&t,TIME_UTC);return (double)t.tv_sec+t.tv_nsec*1e-9;}
static double bench(void (*run)(void)) {
    double total=0;const unsigned rounds=400;
    for(unsigned r=0;r<rounds;r++){
        scene(r+1,1);memcpy(before,memory+OBJECTS,sizeof before);
        for(int k=0;k<5;k++){memcpy(memory+OBJECTS,before,sizeof before);heap_reset();first_count=0;enter(UNITS,0,6);const double t=seconds();run();total+=seconds()-t;}
    }
    return total*1e6/rounds/5;
}
int main(int argc,char **argv) {
    const int count=argc>2?atoi(argv[2]):1000;
    if(argc>1&&!strcmp(argv[1],"bench")){const double a=bench(ENTRY),b=bench(void_shade_move);printf("original %.1f us, native %.1f us, %.1fx\n",a,b,a/b);return 0;}
    if(argc>1&&!strcmp(argv[1],"router")){
        noisy=1;
        for(int i=0;i<count;i++){scene((uint32_t)i%64+1,0);heap_reset();first_count=0;enter(UNITS,0,6);void_shade_move_dispatch();if(g_esp!=STACK+4+4*ARGUMENTS||live_blocks)fail("router");}
        printf("originals %u of %d\n",oracle_calls,count);return 0;
    }
    for(case_number=1;case_number<=count;case_number++){
        scene((uint32_t)case_number,0);
        const uint32_t view=below(3)?0:0x7000+below(2),other=UNITS+0x100*(1+below(unit_count-1));
        compare(UNITS,view,below(12)?6:5);                              /* as 0055C480: the active unit, */
        compare(below(20)?other:0,view,7);                             /* then the one under the cursor */
    }
    printf("cases=%u tinted=%u both=%u placing=%u flying=%u big=%u moat=%u blocked=%u taller=%u larger=%u gone=%u original_calls=%llu native_calls=%llu\n",
           seen.cases,seen.tinted,seen.both,seen.placing,seen.flying,seen.big,seen.moat,seen.blocked,seen.taller,seen.larger,seen.gone,
           (unsigned long long)original_calls,(unsigned long long)native_calls);
    return 0;
}
'''

NATIVE_HOST = r'''
#include <stdint.h>
extern uint8_t memory[];
#define VOID_GUEST_BASE ((uintptr_t)memory)
#define RECOMP_X87_WINDOW
#include "recomp_types.h"
const char *void_data_dir(void);
void void_log(const char *fmt, ...);
uint64_t void_perf_now_ns(void);
_Noreturn void void_fatal(const char *fmt, ...);
'''


class ShadeNativeTest(unittest.TestCase):
    bodies = None

    @classmethod
    def setUpClass(cls):
        cls.bodies = production_bodies()

    def probe(self, edition, label, source=None):
        out = HERE / ("probe-" + label)
        out.mkdir(parents=True, exist_ok=True)
        entry = ADDRESSES[edition].get("0055BA00", "0055BA00")
        own = [address for addresses in UNITS[edition].values() for address in addresses.split()]
        text = [self.bodies[edition + ":" + address] for address in own]
        declared = set(own) | {ADDRESSES[edition].get("00879240", "00879240"), MALLOC[edition], DUMP[edition]}
        called = set(re.findall(r"\bsub_([0-9A-F]{8})\b", "\n".join(text)))
        self.assertLessEqual(called, declared, "a body calls a function the test does not have")
        oracle = "".join("void sub_%s(void);\n" % address for address in sorted(declared)) + "\n".join(text)
        oracle = oracle.replace("void sub_%s(void) {" % entry, "void oracle_entry(void) {", 1)
        words = image_words(edition, DIRECTIONS[edition], 16)
        self.assertEqual({(struct.unpack("<i", struct.pack("<I", words[2 * i]))[0], struct.unpack("<i", struct.pack("<I", words[2 * i + 1]))[0])
                          for i in range(8)}, {(x, y) for x in (-1, 0, 1) for y in (-1, 0, 1)} - {(0, 0)})
        names = {"ENTRY": "sub_" + entry, "FREE": "sub_" + ADDRESSES[edition].get("00879240", "00879240"),
                 "MALLOC": "sub_" + MALLOC[edition], "DUMP": "sub_" + DUMP[edition], "DILATE": "sub_" + DILATE[edition],
                 "ARGUMENTS": "3" if edition == "toe" else "2", "TOE": int(edition == "toe"), "VANILLA": int(edition == "vanilla"),
                 "DIRECTIONS": "0x%Xu" % DIRECTIONS[edition], "DIRECTION_WORDS": ",".join("0x%Xu" % w for w in words),
                 "UNIT_TABLE": slots(UNIT_SLOTS[edition]), "ARENA_TABLE": slots(ARENA_SLOTS[edition]),
                 "ARMY_TABLE": slots(ARMY_SLOTS[edition]), "MOAT_TABLE": slots(MOAT_SLOTS[edition])}
        native = source if source is not None else SOURCE.read_text(encoding="utf-8")
        if edition != "toe":
            from port_patches import legacy_ui_branch
            native = legacy_ui_branch(native.encode(), True).decode()
            native = re.sub(r"\bsub_([0-9A-F]{8})\b", lambda m: "sub_" + ADDRESSES[edition][m[1]], native)
        native = '#define HOMM5_EDITION "%s"\n%s' % (edition, native)
        files = {"probe.c": HARNESS, "oracle.h": oracle, "native.c": native, "host.h": NATIVE_HOST,
                 "names.h": "".join("#define %s %s\n" % item for item in names.items()),
                 "native_mode.h": (ROOT / "android/host/native_mode.h").read_text(encoding="utf-8"),
                 "recomp_types.h": pc_header((ROOT / "android/runtime/recomp_types.h").read_text())}
        for name, content in files.items():
            (out / name).write_text(content, encoding="utf-8")
        stamp = hashlib.sha256("\0".join(files[name] for name in sorted(files)).encode()).hexdigest()
        env, linker = environment("x64")
        if not (out / "probe.exe").is_file() or not (out / "stamp").is_file() or (out / "stamp").read_text() != stamp:
            flags = [CLANG, "/nologo", "/W0", "/O2", "/std:c11", "/D_CRT_SECURE_NO_WARNINGS",
                     "/clang:--target=x86_64-pc-windows-msvc", "/clang:-fno-strict-aliasing", "/clang:-fwrapv",
                     "/clang:-ffp-contract=off"]
            command([*flags, "/c", "probe.c", "/Foprobe.obj"], out, env)
            command([*flags, "/c", "native.c", "/Fonative.obj"], out, env)
            command([linker, "/nologo", "probe.obj", "native.obj", "/OUT:probe.exe", "/STACK:4194304"], out, env)
            (out / "stamp").write_text(stamp)
        return out, env

    def run_probe(self, probe, *arguments, check=True):
        out, env = probe
        result = subprocess.run([str(out / "probe.exe"), *map(str, arguments)], cwd=out, env=env, text=True,
                                capture_output=True, timeout=900, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        if check:
            self.assertEqual(result.returncode, 0, result.stdout[-2000:] + result.stderr[-2000:])
        return result

    def test_all_editions(self):
        for edition in ("toe", "vanilla", "hof"):
            with self.subTest(edition=edition):
                output = self.run_probe(self.probe(edition, edition), "cases", 6000).stdout
                print(edition + ": " + output.strip().splitlines()[-1])
                found = dict((k, int(v)) for k, v in re.findall(r"(\w+)=(\d+)", output.strip().splitlines()[-1]))
                for shape in ("tinted", "both", "placing", "flying", "big", "moat", "blocked", "taller", "larger", "gone"):
                    self.assertGreater(found[shape], 100, shape)
                self.assertGreater(found["original_calls"], 10 * found["native_calls"])

    def test_mode_files(self):
        out, env = probe = self.probe("toe", "toe")
        marks = out / "native-shade-original", out / "native-shade-live"
        try:
            for mark in marks:
                mark.unlink(missing_ok=True)
            self.assertIn("originals 0 of 4", self.run_probe(probe, "router", 4).stdout)
            marks[0].write_bytes(b"1\n")
            self.assertIn("originals 4 of 4", self.run_probe(probe, "router", 4).stdout)
            marks[1].write_bytes(b"0")          # the live file decides when it is there
            self.assertIn("originals 0 of 4", self.run_probe(probe, "router", 4).stdout)
            marks[1].write_bytes(b"1")
            self.assertIn("originals 4 of 4", self.run_probe(probe, "router", 4).stdout)
            marks[1].write_bytes(b"2")
            output = self.run_probe(probe, "router", 1025).stdout
            self.assertIn("originals 1025 of 1025", output)
            self.assertRegex(output, r"compared 1025 calls, \d+ with a tint, 0 differ")
        finally:
            for mark in marks:
                mark.unlink(missing_ok=True)

    def mutant(self, label, old, new, edition="toe"):
        source = SOURCE.read_text(encoding="utf-8")
        self.assertEqual(source.count(old), 1, old)
        result = self.run_probe(self.probe(edition, "mutant-" + label, source.replace(old, new)), "cases", 6000, check=False)
        self.assertNotEqual(result.returncode, 0, label + ": not noticed")
        self.assertIn("DIFFERENTIAL FAIL", result.stderr)

    def test_reject_lost_height_against_width(self):
        self.mutant("width", "if (y >= width || y >= height || x >= width) return 0;", "if (y >= height || x >= width) return 0;")

    def test_reject_wrong_flood_bit(self):
        self.mutant("bit", "+ 5u) & 0x10u) != 0;", "+ 7u) & 0x01u) != 0;")

    def test_reject_wrong_side(self):
        self.mutant("side", "if (!r->side) r->side =", "r->side =")

    def test_reject_wrong_placing_edge(self):
        self.mutant("edge", "x > width - 6;", "x >= width - 6;", "vanilla")

    def test_reject_wrong_slot(self):
        self.mutant("slot", "SHADE_SLOT(0x40u, 0x3Cu, 0x70u)", "SHADE_SLOT(0x40u, 0x3Cu, 0x6Cu)", "hof")

    def test_reject_tint_over_fixed(self):
        self.mutant("fixed", "const int both = !fixed &&", "const int both =")

    def test_reject_leak(self):
        self.mutant("leak", "shade_free(reach.frame, ld32(reach.frame + PATH + 4u));", "(void)0;")

    def test_reject_early_path(self):
        self.mutant("range", "UNIT_RANGE, 0, NULL) > 0)", "UNIT_RANGE, 0, NULL) >= 0)")


if __name__ == "__main__":
    unittest.main()
