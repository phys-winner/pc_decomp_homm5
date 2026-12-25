"""An animated creature's track grows for ever under a map script; only its reader may begin later (void_scene_track_first).
The generated group builder with the contract's seam against the same body without it: the groups it leaves out are the first
ones and ended more than a second ago, the rest, the caller's flag and the registers are equal, and a clock set back to a time
the left out groups may have shown makes the walk ask for all of them again. The original x86 owner visit of a recorded battle,
with the same C function called at the seam, must build the same commands but for those (skipped without the recording)."""
import ctypes
import re
import struct
import subprocess
import sys
import unittest

import x86_dump
from test_mmx_packed import command, environment, pc_header
from test_pick_native import COMMON, HARNESS_H, HOST_H, ORACLE_PREFIX, flags, production, write_changed
from test_scene_native import FACTS as WALK, ROOT, adapt

sys.path.insert(0, str(ROOT / 'tools'))
from code_identity import image
from fpu_cache import HELPERS
from port_patches import load_contract

SOURCE = ROOT / 'android/host/scene_native.c'
# Proved in the original executables. builder: the group builder and the one instruction that calls it; seam: the last instruction
# before its loop; visitor: the caller's visitor from the builder's esp there; methods: CSetRender; second: the list of entries put
# between two of the track; visit: the owner's visit.  Roles of the functions the stubs stand for.
FACTS = {
    'toe': dict(builder=0x8B9AB0, call=0x8BB9FD, seam=0x8B9B2A, register='ebx', size=0x54, visitor=0x240, methods=0xE7B68C, second=0x58, visit=0xB1EB20,
                memmove=0xE0A2A4, strncmp=0xE0A2B0, floats=(0xE156D8,),
                units='0000 0001 0005 0010 0041 0066 0096 0312 0315 0354 0355 0370 0378 0420 0533 0664 0700',
                bodies='''008B9AB0 0087BDE0 0087C900 008B9840 008BA120 008BA3F0 008BA490 00ADFB50 00C84B10 0087C9A0 00401B20 008AD190 008AD2D0
                008B7830 008B7F10 0087BDA0 0087DB70 008BA090 008BA1E0 00505170 00CF60A0 00CF67C0 00CF68E0 00465610 00465640 008AD2A0 0040DBD0
                00404150 00961E90 0041F800 004B5C80 007D8140 00CF66C0 004041C0 007E78B0 00404220''',
                stubs=dict(ALLOCATE='00878FD0', ALLOCATE_2='008791F0', RELEASE='00879240', LAST_STRONG='008C61D0', LAST_WEAK='008C6150',
                           GETTER='00453FF0', GETTER_2='00680240', ANIMATION='008B7CD0')),
    'vanilla': dict(builder=0x879250, call=0x48FB4D, seam=0x8792CA, register='ebx', size=0x50, visitor=0x23C, methods=0xE3CAB4, second=0x54, visit=0x95AF70,
                    memmove=0xDE32A8, strncmp=0xDE32B4,
                    units='0000 0002 0027 0028 0038 0060 0068 0069 0372 0437 0630',
                    bodies='''00879250 004511E0 00453310 004533B0 00493290 00878FD0 00879A30 00879D60 00BBB6A0 00451250 004527B0 00401D60 004528B0
                    00453550 008771A0 00877760 004524C0 0045A790 008799A0 00879B00 004AA740 004532E0 00405030 00405200 004518A0 00961930 004AA110
                    004AA640 00401E10 004511A0 004AC6E0 004ACE50 004ACEE0 00401CE0''',
                    stubs=dict(ALLOCATE='00C000D0', ALLOCATE_2='00C00310', RELEASE='00C00360', LAST_STRONG='00B20550', LAST_WEAK='00B204D0',
                               GETTER='00452B40', GETTER_2='00642090', ANIMATION='00877520')),
    'hof': dict(builder=0x80D860, call=0x8A35EC, seam=0x80D8DA, register='edi', size=0x50, visitor=0x24C, methods=0xDCF814, second=0, visit=0x4F6C10,
                memmove=0xDBA2A8, strncmp=0,
                units='0001 0008 0025 0044 0053 0084 0181 0244 0335 0431 0488 0511',
                bodies='''0080D860 004F48E0 004F4B60 006F00B0 0080DF70 0080E1E0 0080E2C0 00A42E00 004F3800 004F35A0 004F38C0 004F4C00 0080DE40
                0080E040 009F2720 00403300 00403870 004A0860 004F4790 009F20F0 009F2620 004220E0 00421EF0 00943240 0044AFE0 0047EE40 00632160
                00403200''',
                stubs=dict(ALLOCATE='00A999A0', ALLOCATE_2='00A99BC0', RELEASE='00A99C10', LAST_STRONG='00A02160')),
}

PROBE = COMMON + r'''
#define CHECK(x) do{if(!(x)){fprintf(stderr,"TRACK FAIL line %d: %s; case %u\n",__LINE__,#x,cases);exit(1);}}while(0)
enum { STACK=0x10000000, CREATURE=0x11000000, ROOT_VA=0x11010000, OTHER_VA=0x11011000, CLOCK=0x11020000, HEAD=0x11021000, GROUPS=0x11022000, FLAG=0x11023000,
       HELD=0x11030000, NAMES=0x11040000, VERTICES=0x11050000, TRACK=0x12000000, SECOND_VA=0x13000000, HEAP=0x20000000, HEAP_BYTES=0x4000000,
       FAKE_MEMMOVE=0x7FF00010, FAKE_STRNCMP=0x7FF00020, MOST=2100 };
#define NEVER 0xFFFFFFFFu
static unsigned cases,lifted_walks;static uint32_t heap;
void void_scene_native_commands(void);void void_scene_native_dispatch(void);
void track_full(void);void track_late(void);
void recomp_protocol_violation(uint32_t site,uint32_t target,uint32_t regs) {fprintf(stderr,"protocol violation %08x %08x %x\n",site,target,regs);exit(6);}

/* the game's allocator, the end of a counted object, resources that are not loaded (2000 ms, as the game has it then) */
static uint32_t block(uint32_t bytes) {uint32_t at=heap;heap+=(bytes+31u)&~15u;CHECK(heap<HEAP+HEAP_BYTES);memset(memory+at,0xCD,(bytes+15u)&~15u);return at;}
void ALLOCATE(void) {g_eax=block(rd(g_esp+4));g_ecx=0x13570000u;g_edx=0xC6000000u;RETURN(0);}
void ALLOCATE_2(void) {ALLOCATE();}
void RELEASE(void) {g_ecx=0x13570000u;g_edx=0xC6000000u;RETURN(0);}
void LAST_STRONG(void) {CHECK(g_ecx>=HEAP);g_ecx=0x13570000u;g_edx=0xC6000000u;RETURN(4);}                /* only objects made by this body run out of owners */
#ifdef GETTER
void LAST_WEAK(void) {CHECK(0);}
void GETTER(void) {g_eax=0;g_ecx=0x13570000u;g_edx=0xC6000000u;RETURN(0);}
void GETTER_2(void) {g_eax=0;g_ecx=0x13570000u;g_edx=0xC6000000u;RETURN(0);}
void ANIMATION(void) {g_eax=0;g_ecx=0x13570000u;g_edx=0xC6000000u;RETURN(8);}
#endif
static void guest_memmove(void) {uint32_t to=rd(g_esp+4);memmove(memory+to,memory+rd(g_esp+8),rd(g_esp+12));g_eax=to;g_ecx=0x13570000u;g_edx=0xC6000000u;RETURN(0);}
static void guest_strncmp(void) {g_eax=(uint32_t)strncmp((char *)memory+rd(g_esp+4),(char *)memory+rd(g_esp+8),rd(g_esp+12));g_ecx=0x13570000u;g_edx=0xC6000000u;RETURN(0);}
/* the walk (scene_native.c): its list is empty here; the lifted body only counts */
void WALK_ENTRY(void) {++lifted_walks;g_esp+=12;}
void WALK_1(void) {CHECK(0);} void WALK_2(void) {CHECK(0);} void WALK_3(void) {CHECK(0);} void WALK_4(void) {CHECK(0);}
void WALK_5(void) {CHECK(0);} void WALK_6(void) {CHECK(0);} void WALK_7(void) {CHECK(0);}

static void walk(uint32_t root,uint32_t now) {
    wr(CLOCK+0x14,now);g_ecx=root;g_esp=STACK;wr(STACK,0x91919191);wr(STACK+4,now);wr(STACK+8,0);void_scene_native_dispatch();CHECK(g_esp==STACK+12);
}
/* what an entry says, without the places its parts lie at */
typedef struct {uint32_t raw[21],text_bytes,object_bytes,point_bytes;uint8_t text[24],object[0x90],points[60];} entry;
typedef struct {unsigned first,count;} group;
typedef struct {entry entries[MOST*4];group groups[MOST*4];unsigned entry_count,group_count;uint8_t flag;} result;
static result full,late;
static void describe(entry *e,uint32_t at) {
    memset(e,0,sizeof *e);memcpy(e->raw,memory+at,ENTRY_BYTES);
    e->text_bytes=rd(at+12)-rd(at+8);CHECK(e->text_bytes<sizeof e->text);memcpy(e->text,memory+rd(at+8),e->text_bytes);
    e->point_bytes=rd(at+0x3C)-rd(at+0x38);CHECK(e->point_bytes<=sizeof e->points);memcpy(e->points,memory+rd(at+0x38),e->point_bytes);
    uint32_t object=rd(at+0x2C);
    for(unsigned w=2;w<5;w++)e->raw[w]=0;
    for(unsigned w=14;w<17;w++)e->raw[w]=0;
    ((uint8_t *)e->raw)[0x33]=0;e->raw[18]&=0xFFFF;                        /* never written by the copy */
    if(object>=HEAP) {                                                  /* made for this entry: type 4 (a trajectory) or 6 */
        e->raw[11]=1;e->object_bytes=rd(at+4)==4?0x2C:0x90;memcpy(e->object,memory+object,e->object_bytes);
        if(rd(at+4)==4) {CHECK(rd(object+0x10)-rd(object+0xC)==e->point_bytes);CHECK(!memcmp(memory+rd(object+0xC),e->points,e->point_bytes));memset(e->object+0xC,0,12);}
    }
}
static void collect(result *r) {
    r->entry_count=r->group_count=0;
    for(uint32_t g=rd(GROUPS);g!=rd(GROUPS+4);g+=12) {
        group *to=&r->groups[r->group_count++];CHECK(r->group_count<MOST*4);to->first=r->entry_count;
        for(uint32_t e=rd(g);e!=rd(g+4);e+=ENTRY_BYTES) {CHECK(r->entry_count<MOST*4);describe(&r->entries[r->entry_count++],e);}
        to->count=r->entry_count-to->first;
    }
    r->flag=memory[FLAG];
}
static uint8_t before[MOST*0x54],second_before[0x4000];
static void build(void (*body)(void),result *r,uint32_t visitor,uint32_t entries,uint32_t inserted) {
    state s;const uint32_t esp=STACK-0x1000;state_random(&s,esp);s.cw=0x0C7F;g_fpu_cw=s.cw;fp_cw_masks(s.cw);s.masks[0]=g_fp_round_mask;s.masks[1]=g_fp_store_mask;s.r[1]=CREATURE;
    memset(memory+STACK-0x4000,0xA5,0x5000);heap=HEAP;wr(GROUPS,0);wr(GROUPS+4,0);wr(GROUPS+8,0);memory[FLAG]=0x77;
    wr(esp,0x92929292);wr(esp+4,GROUPS);wr(esp+8,FLAG);wr(esp-0xC0+VISITOR,visitor);
    memcpy(before,memory+TRACK,entries*ENTRY_BYTES);memcpy(second_before,memory+SECOND_VA,inserted*ENTRY_BYTES);
    state_set(&s);body();
    CHECK(g_esp==esp+12&&g_ebx==s.r[3]&&g_ebp==s.r[5]&&g_esi==s.r[6]&&g_edi==s.r[7]);
    CHECK(rd(CREATURE+0x2C)==TRACK&&rd(CREATURE+0x30)==TRACK+entries*ENTRY_BYTES);
    CHECK(!memcmp(before,memory+TRACK,entries*ENTRY_BYTES)&&!memcmp(second_before,memory+SECOND_VA,inserted*ENTRY_BYTES));   /* game state */
    collect(r);
}
static uint32_t starts[MOST];static unsigned count,extra;
static void put(uint32_t at,uint32_t start,uint32_t type,uint32_t mark) {
    for(unsigned w=0;w<ENTRY_BYTES;w+=4)wr(at+w,(uint32_t)next64()&0x3FFFFFFFu);
    unsigned text=rnd(16),name=NAMES+16*rnd(16),points=rnd(5);
    wr(at,start);wr(at+4,type);wr(at+8,name);wr(at+12,name+text);wr(at+16,name+text+1);
    wr(at+0x2C,one_in(3)?HELD+0x40*rnd(4):0);wr(at+0x34,mark);
    wr(at+0x38,points?VERTICES:0);wr(at+0x3C,points?VERTICES+12*points:0);wr(at+0x40,points?VERTICES+60:0);
}
static void creature(void) {
    memset(memory+CREATURE,0,0x200);wr(CREATURE+0x2C,TRACK);wr(CREATURE+0x30,TRACK+count*ENTRY_BYTES);wr(CREATURE+0x34,TRACK+MOST*ENTRY_BYTES);
    for(unsigned i=0;i<count;i++)put(TRACK+i*ENTRY_BYTES,starts[i],rnd(3)?1+i%2*2:rnd(8),i);
    for(unsigned k=0;k<4;k++)wr(HELD+0x40*k+4,0x40000);
#if SECOND
    wr(CREATURE+SECOND,SECOND_VA);wr(CREATURE+SECOND+4,SECOND_VA+extra*ENTRY_BYTES);wr(CREATURE+SECOND+8,SECOND_VA+0x4000);
    for(unsigned k=0;k<extra;k++)put(SECOND_VA+k*ENTRY_BYTES,count?starts[rnd(count)]+rnd(4)*(uint32_t)rnd(1500):rnd(9000),3,0x10000u+k);
#endif
}
static uint32_t version=0x40000000u;
/* A scene at ROOT_VA nobody has seen: a version smaller than the last one (a loaded game). Its first walk is at time 1. */
static void scene(int walked) {
    memset(memory+ROOT_VA,0,0x200);wr(ROOT_VA,METHODS);wr(ROOT_VA+0x1C,CLOCK);wr(ROOT_VA+0x68,HEAD);wr(HEAD,HEAD);wr(HEAD+4,HEAD);wr(ROOT_VA+0xB4,version-=8);
    if(walked){walk(ROOT_VA,1);CHECK(rd(ROOT_VA+0xB4)==version);}
}
static int over(uint32_t end,uint32_t now) {return end&&now>end&&now-end>1000u;}
static uint32_t end_of(const result *r,unsigned g) {return g+1<r->group_count?r->entries[r->groups[g+1].first].raw[0]:0;}

/* Both bodies on the creature; returns how many groups the second leaves out. */
static unsigned compare(uint32_t visitor,uint32_t now) {
    wr(CLOCK+0x14,now);build(track_full,&full,visitor,count,extra);build(track_late,&late,visitor,count,extra);
    CHECK(late.group_count<=full.group_count&&late.flag==full.flag);
    unsigned left=full.group_count-late.group_count,entries=full.entry_count-late.entry_count;
    for(unsigned g=0;g<late.group_count;g++)CHECK(late.groups[g].count==full.groups[left+g].count&&late.groups[g].first+entries==full.groups[left+g].first);
    for(unsigned e=0;e<late.entry_count;e++)CHECK(!memcmp(&late.entries[e],&full.entries[entries+e],sizeof(entry)));
    for(unsigned g=0;g<left;g++)CHECK(full.groups[g].count&&over(end_of(&full,g),now));          /* the walk would drop these */
    return left;
}
static unsigned long long left_out,built;static unsigned skipping,checked_back,endless;
static struct {unsigned full,late,first,flag;} last;                    /* of the last one() */
static void one(uint32_t now) {
    ++cases;scene(1);creature();unsigned left=compare(ROOT_VA,now);left_out+=left;built+=full.group_count;skipping+=left>0;
    last.full=full.group_count;last.late=late.group_count;last.first=late.entry_count?late.entries[0].raw[13]:0;last.flag=late.flag;
    uint32_t latest=0;int rising=count>0;
    for(unsigned i=0;i<count;i++)if(i&&(!starts[i]||starts[i]<=starts[i-1]))rising=0;
    for(unsigned k=0;k<extra;k++)if(count&&!starts[0]&&!rd(SECOND_VA+k*ENTRY_BYTES)){rising=0;CHECK(!left);++endless;}
    if(rising) {                                                       /* one entry that is over stays, no more */
        unsigned ended=0;for(unsigned i=1;i<count;i++)ended+=over(starts[i],now);
        CHECK(late.entry_count&&late.entries[0].raw[13]==(ended?ended-1:0));
    }
    if(left) {
        for(unsigned i=0;i<=late.entries[0].raw[13];i++)if(starts[i]>latest)latest=starts[i];
        for(unsigned g=0;g<left;g++)CHECK(end_of(&full,g)<=latest);
        walk(ROOT_VA,now);CHECK(rd(ROOT_VA+0xB4)==version);
        if(latest+1<now){walk(ROOT_VA,latest+1);CHECK(rd(ROOT_VA+0xB4)==version);}
        walk(ROOT_VA,latest);CHECK(rd(ROOT_VA+0xB4)==NEVER);++checked_back;                       /* every owner is visited again */
        wr(ROOT_VA+0xB4,version+1);
        for(unsigned g=0;g<left;g++)if(full.entries[full.groups[g].first].raw[0]<latest)goto shown;
        return;
shown:  compare(ROOT_VA,latest);                                       /* and builds what is shown at that time */
    } else {walk(ROOT_VA,now);CHECK(rd(ROOT_VA+0xB4)==version);}
}
static void random_track(void) {
    static const uint32_t gaps[]={1,2,999,1000,1001,2000,2500};
    count=one_in(200)?100+rnd(300):rnd(one_in(3)?40:8);extra=SECOND?rnd(5)*(rnd(2)):0;
    uint32_t t=one_in(4)?0:1+rnd(100000);const int wild=rnd(3);
    for(unsigned i=0;i<count;i++) {
        starts[i]=t;
        if(wild&&one_in(wild==1?12:3)) {
            const unsigned what=rnd(5);
            if(what==0)starts[i]=0;else if(what==1&&i)starts[i]=starts[i-1];else if(what==2)starts[i]=t>4000?t-rnd(4000):t;else if(what==3)starts[i]=t+100000+rnd(5000);else starts[i]=rnd(200000);
        }
        t+=one_in(2)?gaps[rnd(7)]:1+rnd(3000);
    }
}
/* The same as a library: the original x86 visit runs in an emulator, its test calls the C function on copies of what it reads. */
__declspec(dllexport) void attach(const char *folder) {machine();strcpy(data_folder,folder);commit(STACK-0x10000,STACK+0x10000);commit(CREATURE,VERTICES+0x10000);}
__declspec(dllexport) void poke(uint32_t va,const void *from,uint32_t bytes) {commit(va,va+bytes);memcpy(memory+va,from,bytes);}
__declspec(dllexport) uint32_t peek(uint32_t va) {return rd(va);}
__declspec(dllexport) void walk_at(uint32_t root,uint32_t now) {wr(root+0x68,HEAD);wr(HEAD,HEAD);wr(HEAD+4,HEAD);walk(root,now);}
int main(int argc,char **argv) {
    unsigned rounds=20000;const char *marker=0;
    for(int a=1;a<argc;a++) {if(!strncmp(argv[a],"cases=",6))rounds=(unsigned)atoi(argv[a]+6);else marker=argv[a];}
    machine();rng=0x9E3779B97F4A7C15ull;
    commit(STACK-0x10000,STACK+0x10000);commit(CREATURE,VERTICES+0x10000);commit(TRACK,TRACK+MOST*0x54+0x1000);commit(SECOND_VA,SECOND_VA+0x8000);commit(HEAP,HEAP+HEAP_BYTES);
    load_file("../image.bin",0x400000);FILE *f;
    strcpy(data_folder,".");void_dispatch_add(FAKE_MEMMOVE,guest_memmove);void_dispatch_add(FAKE_STRNCMP,guest_strncmp);
    wr(MEMMOVE_SLOT,FAKE_MEMMOVE);if(STRNCMP_SLOT)wr(STRNCMP_SLOT,FAKE_STRNCMP);
    for(unsigned i=0;i<256;i++)memory[NAMES+i]=(uint8_t)('a'+i%23);
    for(unsigned i=0;i<15;i++)wrf(VERTICES+4*i,unit());
    remove("scene-original");remove("scene-retire-original");remove("scene-track-original");
    if(marker) {                                                       /* each of the three brings back every group */
        const int on=argv[argc-1][strlen(argv[argc-1])-1]=='1';char name[64];snprintf(name,sizeof name,"%.*s",(int)strlen(marker)-2,marker);
        f=fopen(name,"wb");CHECK(f);fputc(on?'1':'0',f);fclose(f);unsigned left=0;
        for(unsigned k=0;k<300;k++) {
            ++cases;random_track();scene(1);creature();uint32_t now=300000;left+=compare(ROOT_VA,now);
            if(on){walk(ROOT_VA,2);CHECK(rd(ROOT_VA+0xB4)==version);}
        }
        CHECK(on?!left:left>0);CHECK(!strcmp(name,"scene-original")&&on?lifted_walks>0:!lifted_walks);remove(name);printf("PASS %s %d, left out %u\n",name,on,left);return 0;
    }
    /* A script's track: two entries for every call. One entry that is over stays. */
    for(unsigned k=0;k<4;k++) {
        static const unsigned lengths[]={2,100,400,2000};count=lengths[k];extra=0;for(unsigned i=0;i<count;i++)starts[i]=i*1600u;
        one((count-1)*1600u+100);CHECK(last.late==(count<3?2u:3u)&&last.full==count);printf("%u entries: %u groups, now %u; ",count,last.full,last.late);
    }
    /* the last end exactly at the limit, and one past it */
    count=4;for(unsigned i=0;i<4;i++)starts[i]=1000+i*5000u;
    for(unsigned k=0;k<2;k++){one(11000+1000+k);CHECK(last.first==k);}
    /* a single idle entry at the end: the caller's flag */
    count=3;starts[0]=5;starts[1]=10;starts[2]=20;one(90000);CHECK(!last.flag&&last.late==2);
    /* other visitors, a scene without a walk, a loaded one with a smaller version at a known address: every group */
    count=50;for(unsigned i=0;i<50;i++)starts[i]=i*3000u;
    scene(1);creature();CHECK(compare(ROOT_VA,900000)==48);wr(ROOT_VA,METHODS+4);CHECK(!compare(ROOT_VA,900000));wr(ROOT_VA,METHODS);
    memcpy(memory+OTHER_VA,memory+ROOT_VA,0x200);CHECK(!compare(OTHER_VA,900000));
    scene(0);CHECK(!compare(ROOT_VA,900000));walk(ROOT_VA,900000);CHECK(compare(ROOT_VA,900000)==48);
    /* the clock's far end */
    count=6;for(unsigned i=0;i<6;i++)starts[i]=0xFFFF0000u+i*2000u;one(0xFFFFFFF0u);CHECK(last.first==4);
    for(unsigned k=0;k<rounds;k++) {
        static const uint32_t near[]={0,1,999,1000,1001,1002,2000};random_track();
        one(one_in(3)?rnd(400000):(count?starts[rnd(count)]:0)+near[rnd(7)]);
    }
    CHECK(skipping>rounds/8&&checked_back>rounds/8&&(!SECOND||endless>rounds/100));
    printf("PASS %u tracks: %u shortened, %llu of %llu groups left out, clock set back %u times\n",cases,skipping,left_out,built,checked_back);return 0;
}
'''

BROKEN = {
    'a group kept at the limit': ('now - start <= SCENE_RETIRE) break;', 'now - start < SCENE_RETIRE) break;'),
    'an end of 0 is endless': ('if (!start || start >= now ||', 'if (start >= now ||'),
    'a start in the future': ('if (!start || start >= now || now - start', 'if (!start || now - start'),
    'one entry too late': ('first = i - 1;', 'first = i;'),
    'an inserted start of 0': ('if (!previous && inserted)', 'if (0)'),
    'an equal start': ('if (previous < start) {', 'if (previous <= start) {'),
    'the first entry is not over': ('if (previous >= now || now - previous <= SCENE_RETIRE) return 0;', ''),
    'a clock set back is not noticed': ('if (until > ends->until) ends->until = until;', ''),
    'only the last end is remembered': ('until = latest;', 'until = previous;'),
    'any visitor': (' || MEM32(visitor) != methods', ''),
    'a loaded game': ('return i < 8 && MEM32(list + 0xB4) >= scene_clocks[i].version ?', 'return i < 8 ?'),
    'the index stays at 0': ('MEM32(frame + 0x18) = first;', ''),
    'the offset stays at 0': ('return MEM32(frame + 0x14) = first * size;', 'return first * size;'),
    'an entry of another size': ('MEM32(frame + 0x14) = first * size;', 'MEM32(frame + 0x14) = first * (size ^ 4u);'),
}


def seam(edition):
    entries = [p for p in load_contract(edition)['generated_patches'] if 'void_scene_track_first' in p['new']]
    assert len(entries) == 1, entries
    return entries[0]


def text_of(source=None):
    return (source or SOURCE.read_text(encoding='utf-8')).replace('\r\n', '\n')


class Bench:
    """An edition's bodies and probe, compiled once; the host source, exact or broken, linked to them."""

    def __init__(self, edition):
        facts = self.facts = FACTS[edition]
        self.edition, self.base = edition, ROOT / 'build/tests/scene-track' / edition
        self.base.mkdir(parents=True, exist_ok=True)
        made = production(edition, facts['bodies'].split(), {}, self.base, {edition: {f'game_{u}.c' for u in facts['units'].split()}})
        # calls routed to host replacements go to the lifted bodies again: the address is in the line's comment
        routed = re.compile(r'(\bRECOMP_\w+\()void_\w+([^\n]*/\* 0x[0-9A-F]{8}: (?:call|jmp) 0x([0-9a-f]+) )')
        bodies = {a: routed.sub(lambda m: f'{m[1]}sub_{int(m[3], 16):08X}{m[2]}', t) for a, t in made['bodies'].items()}
        name, patch = f"{facts['builder']:08X}", seam(edition)
        self.late = bodies.pop(name)
        call = re.findall(r'\{ extern uint32_t void_scene_track_first\([^)]*\);\n\s*(\w+) = void_scene_track_first\([^;]*\); \}', self.late)
        assert call == [facts['register']], call
        self.full = re.sub(r'\{ extern uint32_t void_scene_track_first\([^)]*\);\n[^\n]*\); \}', '', self.late)
        assert 'void_scene_track_first' not in self.full and self.late.count('\n') == self.full.count('\n') + 1 and patch['module'] == 'game'
        self.rest = '\n'.join(bodies.values())
        self.head = 'sub_' + name + '(void)'
        self.names = sorted({n for body in (self.late, self.rest) for n in re.findall(r'\bsub_([0-9A-F]{8})\b', body)})
        known = set(bodies) | {name} | set(facts['stubs'].values())
        assert set(self.names) <= known, set(self.names) - known
        im = image(edition)
        write_changed(self.base / 'image.bin', im.memory)
        entry, _, calls = WALK[edition]
        defines = {**{k: 'sub_' + v for k, v in facts['stubs'].items()}, 'WALK_ENTRY': 'sub_' + entry, 'ENTRY_BYTES': facts['size'], 'VISITOR': facts['visitor'],
                   'METHODS': f"0x{facts['methods']:X}u", 'SECOND': facts['second'], 'MEMMOVE_SLOT': facts['memmove'], 'STRNCMP_SLOT': facts['strncmp'],
                   'IMAGE_END': f'0x{im.base + im.size:X}u'}
        self.probe = ''.join(f'#define {k} {v}\n' for k, v in defines.items())
        shared = set(facts['stubs'].values())                            # a function both use has one stub
        text = PROBE
        for i, address in enumerate(calls):
            text = text.replace(f'void WALK_{i + 1}(void) {{CHECK(0);}}', '' if address in shared | set(bodies) else f'void sub_{address}(void) {{CHECK(0);}}')
        self.probe += text
        model = ''.join('#define ' + f[2:].replace('=', ' ', 1) + '\n' for f in made['defines'])
        self.shared = {'harness.h': HARNESS_H, 'model.h': model, 'host.h': HOST_H, 'native_mode.h': (ROOT / 'android/host/native_mode.h').read_text(encoding='utf-8'),
                       'instruction_math.h': (ROOT / 'android/runtime/instruction_math.h').read_text(encoding='utf-8'),
                       'recomp_types.h': '#include "model.h"\n' + pc_header((ROOT / 'android/runtime/recomp_types.h').read_text())}
        self.env, self.linker = environment('x64')

    def build(self, label, source=None, late=None):
        out = self.base / label
        out.mkdir(parents=True, exist_ok=True)
        late = late or self.late
        oracle = (ORACLE_PREFIX + HELPERS + ''.join(f'void sub_{n}(void);\n' for n in self.names) + self.rest + '\n'
                  + self.full.replace(self.head, 'track_full(void)', 1) + '\n' + late.replace(self.head, 'track_late(void)', 1))
        for name, text in {**self.shared, 'probe.c': self.probe, 'oracle.c': oracle, 'kernel.c': adapt(text_of(source), self.edition)}.items():
            (out / name).write_text(text, encoding='utf-8')
        for name in ('oracle', 'probe', 'kernel'):
            command([*flags(), '/c', name + '.c', f'/Fo{name}.obj'], out, self.env)
        command([self.linker, '/nologo', 'probe.obj', 'oracle.obj', 'kernel.obj', '/OUT:probe.exe', '/STACK:16777216'], out, self.env)
        command([self.linker, '/nologo', '/DLL', 'probe.obj', 'oracle.obj', 'kernel.obj', '/EXPORT:void_scene_track_first', '/OUT:probe.dll'], out, self.env)
        return out

    def run(self, out, *args):
        return subprocess.run([str(out / 'probe.exe'), *map(str, args)], cwd=out, env=self.env, text=True, capture_output=True, timeout=600, creationflags=subprocess.CREATE_NO_WINDOW)


class Visits:
    """The owners of the recorded scene, visited by the original code: every entry built, then with the C function's start."""
    LATER = 4000000

    def __init__(self, test, bench, path):
        self.test, self.facts, self.m = test, bench.facts, x86_dump.Machine(path)
        self.lib = ctypes.CDLL(str(bench.build('library') / 'probe.dll'))
        self.lib.attach(str(bench.base / 'library').encode())
        m, x = self.m, self.m.x
        self.late, self.creature, self.firsts, self.known = False, None, [], set()
        m.uc.hook_add(m.unicorn.UC_HOOK_CODE, self.seam, None, self.facts['seam'], self.facts['seam'])
        # The game's allocator writes nothing into a block: a simple one that fills them makes two visits comparable.
        stubs = self.facts['stubs']
        m.simple_allocator([int(stubs[k], 16) for k in ('ALLOCATE', 'ALLOCATE_2')], int(stubs['RELEASE'], 16))
        self.register = getattr(x, 'UC_X86_REG_' + self.facts['register'].upper())

    def copy(self, va, size):
        self.lib.poke(va, self.m.read(va, size), size)

    def seam(self, uc, address, size, data):
        m, f = self.m, self.facts
        creature, esp = uc.reg_read(m.x.UC_X86_REG_EBP), uc.reg_read(m.x.UC_X86_REG_ESP)
        visitor = m.u32(esp + f['visitor'])
        self.creature = self.creature or creature
        self.test.assertEqual((visitor, m.u32(visitor), m.u32(esp + 0x14), m.u32(esp + 0x18), uc.reg_read(self.register)), (self.base, f['methods'], 0, 0, 0))
        if not self.late:
            return
        begin, end = m.words(creature + 0x2C, 2)
        second = creature + f['second'] if f['second'] else 0
        for va, count in ((creature, 0x80), (begin, end - begin), (esp, 0x40), (m.u32(visitor + 0x1C), 0x20), (visitor + 0xB4, 4)):
            self.copy(va, count)
        if second and m.u32(second):
            self.copy(m.u32(second), max(m.u32(second + 4) - m.u32(second), 4))
        offset = self.lib.void_scene_track_first(creature, esp, f['size'], second, visitor, f['methods']) & 0xFFFFFFFF
        self.test.assertEqual((self.lib.peek(esp + 0x14), self.lib.peek(esp + 0x18) * f['size']), (offset, offset))
        if creature == self.creature:
            self.firsts.append(offset // f['size'])
        m.put(esp + 0x14, offset, offset // f['size'])
        uc.reg_write(self.register, offset)

    def scenes(self):
        for base in self.m.recording.find(self.facts['methods']):
            table = self.m.u32(self.m.u32(base + 0xB0) + 24)
            i = self.m.u32(table + 4)
            while i:
                yield base, i, self.m.u32(table + 16 * i)
                i = self.m.u32(table + 16 * i + 4)

    def visit(self, late):
        """The owner's commands after a visit: (methods, start, end, the other words)."""
        m, self.late, self.firsts = self.m, late, []
        base, i, owner = self.owner
        before = m.read(self.creature, 0x80), m.read(m.u32(self.creature + 0x2C), m.u32(self.creature + 0x30) - m.u32(self.creature + 0x2C))
        m.call(self.facts['visit'], base + 0xAC, i, owner)
        self.test.assertEqual(before, (m.read(self.creature, 0x80), m.read(m.u32(self.creature + 0x2C), m.u32(self.creature + 0x30) - m.u32(self.creature + 0x2C))))
        begin, end = m.words(m.u32(base + 0xB8) + 12 * i, 2)
        return [m.words(c, 36) for c in m.words(begin, (end - begin) // 4)]

    @staticmethod
    def same(a, b):
        """Equal but for the addresses of blocks made for them."""
        made = range(x86_dump.HEAP, x86_dump.HEAP + x86_dump.HEAP_BYTES)
        return a[0] == b[0] and a[4:6] == b[4:6] and all(p == q or p in made and q in made for p, q in zip(a, b))

    def compare(self, now):
        """The later start leaves out commands that are over and nothing else, in their order (an owner may show two creatures)."""
        full, late = self.visit(False), self.visit(True)
        rest = iter(late)
        expected = next(rest, None)
        for command in full:
            if expected and self.same(command, expected):
                expected = next(rest, None)
            else:
                self.test.assertTrue(command[5] and now > command[5] and now - command[5] > 1000, (command, expected))
        self.test.assertIsNone(expected)
        return len(full), len(late)

    def check(self):
        m, size, owners, stopped, totals, tracks, kinds = self.m, self.facts['size'], 0, 0, [0, 0], 0, {}
        for base, i, owner in self.scenes():
            self.base, self.owner, self.creature = base, (base, i, owner), None
            clock = m.u32(base + 0x1C) + 0x14
            now = m.u32(clock)
            if base not in self.known:
                self.copy(base, 0x200); self.lib.poke(m.u32(base + 0x1C), bytes(0x20), 0x20); self.lib.walk_at(base, 1); self.known.add(base)
            self.late = False
            try:
                m.call(self.facts['visit'], base + 0xAC, i, owner)
            except x86_dump.Stopped:
                stopped += 1
                continue
            if self.creature is None:
                continue
            begin, end, room = m.words(self.creature + 0x2C, 3)
            kind = (m.u32(self.creature + 0x10), (end - begin) // size)
            kinds[kind] = kinds.get(kind, 0) + 1
            if kinds[kind] > 25:
                continue
            owners += 1
            entries = [m.read(begin + k * size, size) for k in range((end - begin) // size)]
            m.put(clock, now + self.LATER)
            for length in (0, 2, 9, 60):                            # the recorded track, and ones a script made of its entries
                if length:
                    first = now + self.LATER - 700 - (length - 1) * 1500
                    blob = b''.join(struct.pack('<2I', first + k * 1500, 1 if (length - k) % 2 else 3) + entries[k % len(entries)][8:] for k in range(length))
                    at = m.allocate(len(blob))
                    m.write(at, blob)
                    m.put(self.creature + 0x2C, at, at + len(blob), at + len(blob))
                try:
                    full, late = self.compare(now + self.LATER)
                except x86_dump.Stopped:
                    stopped += 1
                    continue
                self.test.assertEqual(self.firsts, [max(0, length - 3)] if length else [0 if len(entries) < 3 else self.firsts[0]])
                totals[0] += full; totals[1] += late; tracks += 1
            m.put(self.creature + 0x2C, begin, end, room)
            m.put(clock, now)
        self.test.assertGreater(owners, 5)
        print(f"{self.facts['visit']:08X}: {owners} creatures, {tracks} tracks, {totals[0]} commands, {totals[1]} with the later start; {stopped} runs left the known code")


class SceneTrackTest(unittest.TestCase):
    benches = {}

    def bench(self, edition):
        if edition not in self.benches:
            self.benches[edition] = Bench(edition)
        return self.benches[edition]

    def test_groups_and_clock_of_all_editions(self):
        for edition in FACTS:
            with self.subTest(edition=edition):
                bench = self.bench(edition)
                out = bench.build('exact')
                done = bench.run(out)
                self.assertEqual(done.returncode, 0, done.stdout + done.stderr); self.assertIn('PASS', done.stdout); print(edition + ': ' + done.stdout.strip())
                for marker in ('scene-track-original', 'scene-retire-original', 'scene-original'):
                    for value in (1, 0):
                        done = bench.run(out, f'{marker}={value}')
                        self.assertEqual(done.returncode, 0, done.stdout + done.stderr); self.assertIn(f'PASS {marker} {value}', done.stdout)

    def test_broken_variants_are_rejected(self):
        source = text_of()
        begin = source.index('static scene_clock *scene_clock_known('); end = source.index('void void_scene_native_commands(void)', begin)
        for edition in ('toe', 'hof'):
            bench = self.bench(edition)
            for name, (old, new) in BROKEN.items():
                if name == 'an inserted start of 0' and not bench.facts['second']:
                    continue
                with self.subTest(edition=edition, broken=name):
                    self.assertEqual(source[begin:end].count(old), 1)
                    done = bench.run(bench.build('broken', source[:begin] + source[begin:end].replace(old, new) + source[end:]))
                    self.assertNotEqual(done.returncode, 0, done.stdout); print(f"{edition}, {name}: {(done.stderr.strip().splitlines() or ['stopped with %X' % (done.returncode & 0xFFFFFFFF)])[0]}")

    def test_broken_seams_are_rejected(self):
        for edition, facts in FACTS.items():
            bench = self.bench(edition); size, visitor = f"0x{facts['size']:X}u", f"0x{facts['visitor']:X}"
            second = ((f"ebp + 0x{facts['second']:X}", '0'),) if facts['second'] else ()
            for old, new in (*second, (facts['register'] + ' = void_scene_track_first', '(void)void_scene_track_first'), (size, f"0x{facts['size'] ^ 4:X}u"),
                             (f'esp + {visitor}', f"esp + 0x{facts['visitor'] + 4:X}"), (f"0x{facts['methods']:08X}u", f"0x{facts['methods'] + 4:08X}u")):
                with self.subTest(edition=edition, broken=new):
                    at = bench.late.index('void_scene_track_first(uint32_t'); line_end = bench.late.index('); }', at)
                    self.assertEqual(bench.late[at:line_end].count(old), 1, bench.late[at:line_end])
                    done = bench.run(bench.build('broken', late=bench.late[:at] + bench.late[at:line_end].replace(old, new) + bench.late[line_end:]))
                    self.assertNotEqual(done.returncode, 0, done.stdout)

    def test_original_visits_of_a_recorded_battle(self):
        try:
            import unicorn  # noqa: F401
        except ImportError:
            self.skipTest('unicorn missing')
        for edition in FACTS:
            with self.subTest(edition=edition):
                path = x86_dump.recording(edition)
                if path is None:
                    self.skipTest('no battle recording of ' + edition)
                Visits(self, self.bench(edition), path).check()

    def test_the_seam_in_the_original(self):
        """One caller, no pointer to the builder, the instruction the call stands at is a no-op before the loop."""
        for edition, facts in FACTS.items():
            with self.subTest(edition=edition):
                im, builder = image(edition), facts['builder']
                calls = [im.base + m.start() for m in re.finditer(rb'[\xE8\xE9]', im.memory[:-5])
                         if im.base + m.start() + 5 + struct.unpack_from('<i', im.memory, m.start() + 1)[0] == builder]
                self.assertEqual(calls, [facts['call']]); self.assertEqual(im.references(builder), [])
                self.assertEqual(im.vtable_class(facts['methods']), '.?AVCSetRender@NRender@@')
                code = {i.address: i for i in im.instructions(builder)}
                self.assertEqual(code[facts['seam']].mnemonic + ' ' + code[facts['seam']].op_str, 'lea ebx, [ebx]')
                self.assertEqual([i.op_str for a, i in code.items() if a < facts['seam'] and i.mnemonic == 'sub' and i.op_str.startswith('esp')], ['esp, 0xb0'])
                patch = seam(edition)
                self.assertEqual((patch['function'], patch['old']), (f'sub_{builder:08X}', f"    ebx = ebx; /* 0x{facts['seam']:08X}: lea ebx, [ebx] */"))


if __name__ == '__main__':
    unittest.main()
