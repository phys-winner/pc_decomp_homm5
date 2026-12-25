"""Ended render commands leave CSetRender's list: a map script that plays monster animations for ever must not make the
walk longer, and the walk may do nothing else than the lifted body (the oracle) as long as time runs forward. The marker
scene-retire-original = 1 keeps them; that this path equals the lifted body in every bit is test_scene_native.py."""
import re
import unittest

from test_mmx_packed import CLANG, command, environment, pc_header
from test_scene_native import FACTS, HARNESS, ROOT, adapt, transformed

PROBE = HARNESS[:HARNESS.index('static void callback(')] + r'''
/* Callbacks with their real meaning. A command: 0x80 bytes, strong count +4, weak count +8, contents +0x1C. */
enum { OWNERS=9, TRACK=300, FREE_VA=0x60000 };
static unsigned clears,rebuilds,weak_zeros,nodes_freed;static uint32_t free_nodes,world_now;
static void leave(unsigned pop) {g_ecx=0x13570000u;g_edx=0xC6000000u;g_esp+=pop;}
static void weak_zero(void) {
    uint32_t c=g_ecx;assert(!MEM32(c+8));++weak_zeros;
    if(!(MEM32(c+4)&0x7FFFFFFFu))MEM32(c)=0;          /* nobody left: the memory is returned */
    leave(4);
}
static void node_free(void) {uint32_t n=MEM32(g_esp+4);MEM32(n)=free_nodes;free_nodes=n;++nodes_freed;leave(4);}
static void resources_clear(void) {MEM32(g_ecx+0x1C)=MEM32(g_ecx+0x20)=0;++clears;leave(4);}
static void command_rebuild(void) {
    uint32_t c=MEM32(g_esp+4);MEM32(c+0x1C)=0x7700u+c;MEM8(c+0xC)=1;MEM32(c+0x44)=MEM32(g_ecx+0xA4);++rebuilds;leave(8);
}
static void command_mode(void) {g_eax=0;leave(4);}
recomp_func_t void_resolve(uint32_t address) {assert(address==0x1234u);return command_mode;}
#define WEAK_ZERO weak_zero
#define NODE_FREE node_free
#define RESOURCES_CLEAR resources_clear
#define COMMAND_REBUILD command_rebuild
#include "names.h"
#include "oracle.h"
void CANONICAL_ENTRY(void) {oracle_commands();}
#include "actual.h"
#define CHECK(x) do{if(!(x)){fprintf(stderr,"RETIRE FAIL line %d: %s\n",__LINE__,#x);exit(1);}}while(0)

static void (*walk)(void);
static uint32_t next_command,next_node;
static void walk_once(uint32_t root,uint32_t now,uint32_t mode) {
    const uint32_t keep[]={0x11,0x22,0x33,0x44};
    g_ebx=keep[0];g_ebp=keep[1];g_esi=keep[2];g_edi=keep[3];g_esp=STACK_VA;g_ecx=root;
    MEM32(STACK_VA)=0x91919191;MEM32(STACK_VA+4)=now;MEM32(STACK_VA+8)=mode;walk();
    CHECK(g_esp==STACK_VA+12&&g_ebx==keep[0]&&g_ebp==keep[1]&&g_esi==keep[2]&&g_edi==keep[3]);
}
static unsigned length(uint32_t root) {
    uint32_t head=MEM32(root+0x68),previous=head;unsigned n=0;
    for(uint32_t p=MEM32(head);p!=head;previous=p,p=MEM32(p)){CHECK(MEM32(p+4)==previous);CHECK(++n<4096);}
    CHECK(MEM32(head+4)==previous);return n;
}
static uint32_t add(uint32_t root,uint32_t from,uint32_t to) {      /* CSetRender::AddCommand */
    uint32_t c=next_command,n=free_nodes?free_nodes:next_node,head=MEM32(root+0x68);
    if(free_nodes)free_nodes=MEM32(n);else next_node+=16;
    next_command+=0x80;assert(next_command<=FREE_VA&&next_node<=CMD_VA);
    memset(memory+c,0,0x80);MEM32(c)=VT_VA;MEM32(c+4)=1;MEM32(c+8)=1;MEM32(c+0x10)=from;MEM32(c+0x14)=to;MEM32(c+0x44)=UINT32_MAX;
    MEM32(n)=head;MEM32(n+4)=MEM32(head+4);MEM32(n+8)=c;MEM32(MEM32(head+4))=n;MEM32(head+4)=n;return c;
}
static void fresh(uint32_t root,uint32_t head) {
    MEM32(root+0x68)=MEM32(head)=MEM32(head+4)=head;MEM32(root+0xA4)=7;MEM32(root+0xB4)=1;
}
static void start(void (*body)(void)) {
    memset(memory,0,sizeof memory);walk=body;next_node=NODE_VA;next_command=CMD_VA;free_nodes=0;clears=rebuilds=weak_zeros=nodes_freed=0;
    MEM32(VT_VA+0x20)=0x1234;fresh(ROOT_VA,HEAD_VA);fresh(ROOT2_VA,HEAD_VA+0x40);recomp_yield_hook=0;
}
/* A monster animated by a script: every change drops the owner's commands and builds its whole track anew. */
static unsigned play(unsigned changes,uint32_t *state) {
    uint32_t owned[TRACK];unsigned n=0,longest=0;uint32_t now=100000;
    for(unsigned k=1;k<=changes;k++) {
        for(unsigned i=0;i<n;i++) {                                  /* strong count to 0: contents gone, dead flag, memory by weak count */
            MEM32(owned[i]+4)=0x80000000u;if(!MEM32(owned[i]+8))MEM32(owned[i])=0;
        }
        walk_once(ROOT_VA,now,0);next_command=CMD_VA;                  /* the dead are unlinked, their memory is free */
        for(n=0;n<k;n++)owned[n]=add(ROOT_VA,100000+n*2000,n+1<k?100000+(n+1)*2000:0);
        for(unsigned f=0;f<6;f++) {
            now+=333;walk_once(ROOT_VA,now,0);walk_once(ROOT_VA,now,1);
            for(unsigned i=0;i<n;i++) {                              /* what is shown and what is kept */
                CHECK(MEM32(owned[i])==VT_VA&&MEM32(owned[i]+4)==1);
                *state=*state*31u+MEM32(owned[i]+0x1C);*state=*state*31u+MEM32(owned[i]+0x44)+MEM8(owned[i]+0xC);
            }
        }
        if(length(ROOT_VA)>longest)longest=length(ROOT_VA);
        now=100000+k*2000;
    }
    return longest;
}
/* The save game holds the list as a count and the commands in its order (ToE 00B1F9E0: the count is read, that many nodes
 * are made), and the commands with all their fields (0087CD30) in the table of their owners. The version is saved as well:
 * the second game loaded at an address has the smaller one here (with an equal one its owners are visited once more). */
static unsigned saved(uint32_t root,uint32_t *list) {
    unsigned n=0;for(uint32_t p=MEM32(MEM32(root+0x68));p!=MEM32(root+0x68);p=MEM32(p))list[n++]=MEM32(p+8);return n;
}
static uint32_t loaded(uint32_t root,uint32_t head,const uint32_t *list,unsigned n,const uint32_t *owned,unsigned held,uint32_t *now,uint32_t version) {
    for(unsigned i=0;i<held;i++){MEM32(owned[i]+4)=1;MEM32(owned[i]+8)=0;}
    fresh(root,head);MEM32(root+0xB4)=version;
    for(unsigned i=0;i<n;i++) {
        uint32_t p=next_node;next_node+=16;MEM32(p)=head;MEM32(p+4)=MEM32(head+4);MEM32(p+8)=list[i];
        if(list[i])++MEM32(list[i]+8);MEM32(MEM32(head+4))=p;MEM32(head+4)=p;
    }
    uint32_t seen=1;                                                  /* the game goes on: what every command that is not over shows */
    for(unsigned f=0;f<12;f++) {
        *now+=700;walk_once(root,*now,0);walk_once(root,*now,1);
        for(unsigned i=0;i<held;i++) {
            uint32_t c=owned[i],over=MEM32(c+0x14)&&MEM32(c+0x14)<*now;CHECK(MEM32(c)==VT_VA&&MEM32(c+4)==1);
            seen=seen*31u+(over?0u:MEM32(c+0x1C)+MEM32(c+0x44)+MEM8(c+0xC));if(over)CHECK(!MEM32(c+0x1C));
        }
    }
    CHECK(MEM32(root+0xB4)==version);return seen;                           /* nobody asked for a new visit of the owners */
}
/* A game saved by one body and loaded by the other: the old, long list in the new walk, the new, short one in the lifted walk. */
static void saves(void) {
    void (*const bodies[2])(void)={oracle_commands,void_scene_native_commands};uint32_t seen[2][2];unsigned held=40;
    for(unsigned from=0;from<2;from++)for(unsigned to=0;to<2;to++) {
        static uint32_t list[4096];uint32_t owned[40],now=50000;start(bodies[from]);
        for(unsigned i=0;i<held;i++)owned[i]=add(ROOT_VA,i*2000,i+1<held?(i+1)*2000:0);
        walk_once(ROOT_VA,now-1,0);walk_once(ROOT_VA,now,0);unsigned n=saved(ROOT_VA,list);CHECK(n==(from?16u:40u));
        walk=bodies[to];seen[from][to]=loaded(ROOT2_VA,HEAD_VA+0x40,list,n,owned,held,&now,9-from*3);unsigned after=length(ROOT2_VA);
        CHECK(after==(to?12u:n));printf("saved by the %s walk: %u, after loading in the %s one: %u; ",from?"native":"lifted",n,to?"native":"lifted",after);
    }
    CHECK(seen[0][0]==seen[0][1]&&seen[0][0]==seen[1][0]&&seen[0][0]==seen[1][1]);
}
int main(int argc,char **argv) {
    uint32_t shown_lifted=1,shown=1;
    remove("scene-retire-original");
    if(argc>1){FILE *f=fopen("scene-retire-original","wb");CHECK(f);fputs(argv[1],f);fclose(f);}
    start(oracle_commands);unsigned lifted=play(TRACK,&shown_lifted),cleared_lifted=clears;
    CHECK(lifted==TRACK);                                             /* the original: every animation ever played */
    start(void_scene_native_commands);unsigned native=play(TRACK,&shown);
    printf("list after %d animations: lifted %u, native %u; clears %u, %u\n",TRACK,lifted,native,cleared_lifted,clears);
    if(argc>1&&argv[1][0]=='1') {                                     /* the marker: the old walk, and the owners are left alone */
        CHECK(shown==shown_lifted&&native==TRACK&&clears==cleared_lifted);
        start(void_scene_native_commands);add(ROOT_VA,0,5000);walk_once(ROOT_VA,9000,0);walk_once(ROOT_VA,4000,0);
        CHECK(length(ROOT_VA)==1&&MEM32(ROOT_VA+0xB4)==1);remove("scene-retire-original");puts("PASS marker");return 0;
    }
    CHECK(shown==shown_lifted);CHECK(native<=2);CHECK(clears<cleared_lifted/10); /* once for every command built, not on every walk */
    CHECK(MEM32(ROOT_VA+0xB4)==1);

    /* What may leave: over for more than a second; what stays: no end, a later end, ended just now. Unsigned time. */
    start(void_scene_native_commands);
    uint32_t endless=add(ROOT_VA,0,0),later=add(ROOT_VA,0,0x80000005u),just=add(ROOT_VA,0,0x80000000u-1000u),over=add(ROOT_VA,0,0x80000000u-1001u);
    uint32_t held=add(ROOT_VA,0,5);MEM32(held+8)=2;                  /* somebody else has a weak reference */
    walk_once(ROOT_VA,0x80000000u,0);
    CHECK(length(ROOT_VA)==3&&clears==3&&rebuilds==2&&nodes_freed==2&&weak_zeros==1);
    CHECK(MEM32(endless+8)==1&&MEM32(later+8)==1&&MEM32(just+8)==1&&MEM32(over+8)==0&&MEM32(held+8)==1);
    CHECK(MEM32(over)==VT_VA&&MEM32(over+4)==1&&MEM32(held+4)==1);
    CHECK(MEM32(endless+0x1C)&&MEM32(later+0x1C)&&!MEM32(just+0x1C)&&!MEM32(over+0x1C));
    /* The latest end that left is 0x7FFFFC17: a clock set back to a time after it changes nothing, one before it asks for a new visit of the owners, once. */
    walk_once(ROOT_VA,0x80000000u-1000u,0);CHECK(MEM32(ROOT_VA+0xB4)==1);
    walk_once(ROOT_VA,0x80000000u-1001u,0);CHECK(MEM32(ROOT_VA+0xB4)==UINT32_MAX);
    MEM32(ROOT_VA+0xB4)=2;walk_once(ROOT_VA,0x80000000u-1002u,0);CHECK(MEM32(ROOT_VA+0xB4)==2);
    /* Another scene has its own time; an emptied list is still asked. */
    start(void_scene_native_commands);add(ROOT_VA,0,5000);walk_once(ROOT_VA,9000,0);CHECK(!length(ROOT_VA));
    add(ROOT2_VA,0,0);walk_once(ROOT2_VA,10,0);CHECK(MEM32(ROOT2_VA+0xB4)==1&&length(ROOT2_VA)==1);
    walk_once(ROOT_VA,9001,0);CHECK(MEM32(ROOT_VA+0xB4)==1);walk_once(ROOT_VA,5000,0);CHECK(MEM32(ROOT_VA+0xB4)==UINT32_MAX);
    /* A loaded game: a new scene at the old address starts with a smaller version and an earlier clock. Nothing is rebuilt. */
    start(void_scene_native_commands);MEM32(ROOT_VA+0xB4)=9;add(ROOT_VA,0,5000);walk_once(ROOT_VA,9000,0);CHECK(!length(ROOT_VA));
    fresh(ROOT_VA,HEAD_VA);MEM32(ROOT_VA+0xB4)=3;add(ROOT_VA,0,0);walk_once(ROOT_VA,4000,0);CHECK(MEM32(ROOT_VA+0xB4)==3&&length(ROOT_VA)==1);
    /* Its list may have been saved without its ended commands: a time before the first one seen asks for a new visit, once. */
    walk_once(ROOT_VA,4000,1);walk_once(ROOT_VA,4500,0);CHECK(MEM32(ROOT_VA+0xB4)==3);
    walk_once(ROOT_VA,3999,0);CHECK(MEM32(ROOT_VA+0xB4)==UINT32_MAX);MEM32(ROOT_VA+0xB4)=4;walk_once(ROOT_VA,3000,0);CHECK(MEM32(ROOT_VA+0xB4)==4);
    /* More scenes than remembered clocks: the forgotten one is asked again, never missed. */
    start(void_scene_native_commands);MEM32(ROOT_VA+0xB4)=5;add(ROOT_VA,0,5000);walk_once(ROOT_VA,9000,0);CHECK(!length(ROOT_VA));
    for(uint32_t i=0;i<20;i++){uint32_t r=0x4000+i*0x100;fresh(r,HEAD_VA+0x80+i*16);walk_once(r,50,0);CHECK(MEM32(r+0xB4)==1);}
    walk_once(ROOT_VA,9100,0);CHECK(MEM32(ROOT_VA+0xB4)==5);walk_once(ROOT_VA,4900,0);CHECK(MEM32(ROOT_VA+0xB4)==UINT32_MAX);
    saves();puts("PASS retire");return 0;
}
'''


BROKEN = {
    'never leaves': ('goto retire;', ';'),
    'leaves a moment too early': ('overdue > SCENE_RETIRE', 'overdue >= SCENE_RETIRE'),
    'keeps its weak reference': ('if (--SCENE_COMMAND(ecx)->weak_references == 0) {', 'if (0) {'),
    'clock set back unnoticed': ('MEM32(ecx + 0xB4) = UINT32_MAX;', ''),
    'latest end forgotten': ('if (ended > ends->until) ends->until = ended;', ''),
    'saved list trusted': ('clock->until = now ? now - 1 : 0;', 'clock->until = 0;'),
    'new scene taken for the old one': ('i == 8 || version < clock->version', 'i == 8'),
    'marker without effect': ('if (!void_native_mode_get(&keep_ended,', 'if (void_native_mode_get(&keep_ended,'),
}


def marker_readers(source):
    """The functions of a C source (without its comments) that name the marker; '' = outside of any function."""
    source = re.sub(r'/\*.*?\*/|//[^\n]*', '', source, flags=re.S); found = []
    for at in (m.start() for m in re.finditer('scene-retire-original', source)):
        heads = list(re.finditer(r'^(?=\w)[^;={}\n]*?(\w+)\([^;{}]*\)\s*\{', source[:at], re.M))
        closed = not heads or re.search(r'^\}', source[heads[-1].end():at], re.M)
        found.append('' if closed else heads[-1][1])
    return found


class SceneRetireTest(unittest.TestCase):
    def test_marker_is_read_at_first_use(self):
        """void_dispatch_init runs before void_files_init: an init that reads the marker finds no data folder and the mode stays 0."""
        host = ROOT / 'android/host'; source = (host / 'scene_native.c').read_text()
        self.assertEqual(marker_readers(source), ['void_scene_native_commands'])
        self.assertNotRegex(source, r'constructor|\b\w+_init\s*\(')
        self.assertEqual(source.count('void_scene_native_commands('), 2)          # its body and the call of the router
        others = '\n'.join(p.read_text(encoding='utf-8', errors='replace') for p in host.rglob('*.[ch]') if p.name != 'scene_native.c')
        for name in ('scene-retire-original', 'void_scene_native_commands', 'void_scene_native_dispatch'): self.assertNotIn(name, others)
        init = 'void void_scene_native_init(void)\n{\n    void_native_mode_get(&keep, "scene-retire-original", "");\n}\n'
        self.assertEqual(marker_readers(source + init), ['void_scene_native_commands', 'void_scene_native_init'])
        self.assertEqual(marker_readers(source + 'static int keep = read("scene-retire-original");\n'), ['void_scene_native_commands', ''])

    def run_probe(self, edition, folder, broken=None, argument=()):
        entry, unit, calls = FACTS[edition]
        out = ROOT / 'build/tests' / folder; out.mkdir(parents=True, exist_ok=True)
        oracle = '\n'.join(transformed(edition, 'sub_' + a) for a in calls[4:]) + '\n' + transformed(edition, 'sub_' + entry, unit).replace(
            'void sub_' + entry + '(void)', 'void oracle_commands(void)', 1)
        names = '#define CANONICAL_ENTRY sub_' + entry + '\n' + ''.join(
            f'#define sub_{a} {s}\n' for a, s in zip(calls, ('WEAK_ZERO', 'NODE_FREE', 'RESOURCES_CLEAR', 'COMMAND_REBUILD')))
        source = (ROOT / 'android/host/scene_native.c').read_text()
        if broken:
            self.assertEqual(source.count(broken[0]), 1, broken); source = source.replace(*broken)
        files = {'recomp_types.h': pc_header((ROOT / 'android/runtime/recomp_types.h').read_text()), 'host.h': '#include "recomp_types.h"\n',
                 'native_mode.h': (ROOT / 'android/host/native_mode.h').read_text(encoding='utf-8'), 'names.h': names, 'oracle.h': oracle,
                 'actual.h': adapt(source, edition), 'probe.c': PROBE}
        for name, text in files.items(): (out / name).write_text(text, encoding='utf-8')
        env, linker = environment('x64')
        command([CLANG, '/nologo', '/W0', '/O2', '/std:c11', '/D_CRT_SECURE_NO_WARNINGS', '/clang:--target=x86_64-pc-windows-msvc',
                 '/clang:-fno-strict-aliasing', '/clang:-fwrapv', '/c', 'probe.c', '/Foprobe.obj'], out, env)
        command([linker, '/nologo', 'probe.obj', '/OUT:probe.exe', '/STACK:1048576'], out, env)
        return [command([out / 'probe.exe', *a], out, env, check=False) for a in (argument or ((), ('1',), ('0',)))]

    def test_ended_commands_leave_the_list(self):
        for edition in FACTS:
            with self.subTest(edition=edition):
                for done, word in zip(self.run_probe(edition, 'scene-retire-' + edition), ('PASS retire', 'PASS marker', 'PASS retire')):
                    self.assertEqual(done.returncode, 0, done.stdout + done.stderr); self.assertIn(word, done.stdout)
                    print(edition + ': ' + done.stdout.strip().replace('\n', '; '))

    def test_broken_variants_are_rejected(self):
        for name, broken in BROKEN.items():
            with self.subTest(broken=name):
                done = self.run_probe('toe', 'scene-retire-broken', broken, ((),))[0]
                self.assertNotEqual(done.returncode, 0, done.stdout); self.assertIn('RETIRE FAIL', done.stderr); print(name + ': ' + done.stderr.strip())


if __name__ == '__main__':
    unittest.main()
