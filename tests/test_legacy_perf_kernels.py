"""Differential legacy allocator checks against the actual lifted bodies."""
import re
import sys
import unittest
from unittest.mock import patch
from test_static_tls import ROOT, compile_probe
from test_fmod_stream import COMPILER
from test_d3d_lifecycle import function

sys.path.insert(0, str(ROOT / 'tools'))
from port_patches import adapt_host_source, load_contract, native_overrides
from build_android import edition_native_overrides
import build_android as builder
from protocol_transform import apply_protocol


def reference_protocol(edition):
    with patch.object(builder, 'EDITION', edition), patch.object(builder, '_protocol', None):
        return builder.call_protocol()


def signature_fixture(edition, addresses):
    import pefile
    pe = pefile.PE(str(ROOT / 'generated' / edition / 'input/H5_Game.exe'))
    image = pe.get_memory_mapped_image()
    result = []
    for address, count in addresses:
        offset = address - pe.OPTIONAL_HEADER.ImageBase
        data = image[offset:offset + count]
        assert len(data) == count
        literal = ''.join('\\x%02x' % byte for byte in data)
        result.append('memcpy(ADDR(0x%08xu), "%s", %du);' % (address, literal, count))
    pe.close()
    return '\n'.join(result)


HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <io.h>
#define F_OK 0
#define access _access
static unsigned char memory[0x2000000];
#define ADDR(a) (memory+(uint32_t)(a))
#define MEM32(a) (*(uint32_t *)ADDR(a))
#define MEM16(a) (*(uint16_t *)ADDR(a))
#define MEM8(a) (*ADDR(a))
#define FS_BASE 0x100u
static uint32_t g_eax,g_ecx,g_edx,g_ebx,g_esp,g_ebp,g_esi,g_edi;
static uint32_t g_flag_k,g_flag_a,g_flag_b,g_flag_cf;
enum {FK_NONE,FK_CMP,FK_ADD,FK_TEST,FK_BT,FK_FCOM,FK_INC,FK_DEC,FK_EFLAGS};
#define FK_NARROW(k,s) ((k)|((s)<<8))
#define CMP_B(a,b) ((uint32_t)(a)<(uint32_t)(b))
#define CMP_BE(a,b) ((uint32_t)(a)<=(uint32_t)(b))
#define CMP_L(a,b) ((int32_t)(a)<(int32_t)(b))
#define CMP_NS(a,b) (!CMP_S(a,b))
#define HI8(a) ((uint8_t)((a)>>8))
#define CMP_A(a,b) ((uint32_t)(a)>(uint32_t)(b))
#define CMP_EQ(a,b) ((a)==(b))
#define CMP_NE(a,b) ((a)!=(b))
#define CMP_LE(a,b) ((int32_t)(a)<=(int32_t)(b))
#define CMP_S(a,b) ((int32_t)((uint32_t)(a)-(uint32_t)(b))<0)
#define TEST_Z(a,b) (((a)&(b))==0)
#define TEST_NZ(a,b) (((a)&(b))!=0)
#define LO8(a) ((uint8_t)(a))
#define SET_LO8(a,v) ((a)=((a)&0xffffff00u)|(uint8_t)(v))
#define PUSH32(s,v) do {(s)-=4;MEM32(s)=(v);}while(0)
static uint32_t pop32(uint32_t *s) {uint32_t v=MEM32(*s);*s+=4;return v;}
#define POP32_VAL(s) pop32(&(s))
static uint32_t recomp_flags_pack(uint32_t a,uint32_t b,int c,int d) {(void)a;(void)b;(void)c;(void)d;return 0;}
#define RECOMP_REGS_LOCALS uint32_t eax=g_eax,ecx=g_ecx,edx=g_edx,ebx=g_ebx,esp=g_esp,ebp=g_ebp,esi=g_esi,edi=g_edi;
#define RECOMP_REGS_OUT() (g_eax=eax,g_ecx=ecx,g_edx=edx,g_ebx=ebx,g_esp=esp,g_ebp=ebp,g_esi=esi,g_edi=edi)
#define RECOMP_FLAGS_OUT() (g_flag_k=_flag_k,g_flag_a=_flag_a,g_flag_b=_flag_b,g_flag_cf=_cf)
#define RECOMP_FLAGS_IN() (_flag_k=g_flag_k,_flag_a=g_flag_a,_flag_b=g_flag_b,_cf=g_flag_cf)
#define RECOMP_ENTER(a) ((void)0)
#define RECOMP_BACKEDGE() ((void)0)
#define RECOMP_CALL(a) abort()
#define RECOMP_CALL_P(...) abort()
#define RECOMP_ICALL_P(...) abort()
#define RECOMP_ITAIL_P(...) abort()
#define RECOMP_EXIT_P(m) RECOMP_REGS_OUT()
#define RECOMP_ICALL(a) abort()
#define RECOMP_ITAIL(a) abort()
static int void_vm_readable(uint32_t a,uint32_t n) {return a && (uint64_t)a+n<=sizeof memory;}
static const char *void_data_dir(void) {return ".";}
static void void_log(const char *s,...) {(void)s;}
/*LIFTED*/
/*NATIVE*/
static void reset(void) {
 memset(memory,0,sizeof memory);
 g_eax=0xdeadbeef;g_ecx=0x123456;g_edx=0xabcdef;g_ebx=0x13;g_ebp=0x14;g_esi=0x15;g_edi=0x16;g_esp=0x10000;
 MEM32(g_esp)=0x777777;MEM32(FS_BASE+0x2c)=0x200;MEM32(0x200)=0x300;
 MEM32(0x300+ALLOC_OWNER_OFFSET)=1;MEM32(ALLOC_BASE)=0x1200000;
 MEM32(ALLOC_LAST_SIZE)=0xffffffff;mode=1;
}
static void compare(struct plan *p,void (*original)(void)) {
 uint32_t esp=g_esp,ebx=g_ebx,ebp=g_ebp,esi=g_esi,edi=g_edi;
 original();
 if(g_eax!=p->eax || g_ecx!=p->ecx || g_edx!=p->edx || g_esp!=esp+4)
  fprintf(stderr,"arg=%x eax=%x/%x ecx=%x/%x edx=%x/%x esp=%x/%x\n",MEM32(esp+4),g_eax,p->eax,g_ecx,p->ecx,g_edx,p->edx,g_esp,esp+4);
 assert(g_eax==p->eax && g_ecx==p->ecx && g_edx==p->edx && g_esp==esp+4);
 assert(g_ebx==ebx && g_ebp==ebp && g_esi==esi && g_edi==edi);
 assert(g_flag_k==p->fk && g_flag_a==p->fa && g_flag_b==p->fb && !g_flag_cf);
 for(int i=0;i<p->writes;++i)assert(MEM32(p->addr[i])==p->val[i]);
}
int main(void) {
 struct plan p;
 const uint32_t sizes[]={0,1,8,9,0x8000};
 for(unsigned i=0;i<sizeof sizes/sizeof *sizes;++i) {
  reset();uint32_t n=sizes[i],slot=ALLOC_HEADS+4*bucket_of(n?n:1);
  MEM32(slot)=0x1200100;MEM32(0x1200100)=0x1200200;MEM32(g_esp+4)=n;
  assert(plan_alloc(n,&p));compare(&p,ALLOC_LIFTED);
  reset();MEM32(slot)=0x1200100;MEM32(0x1200100)=0x1200200;
  MEM32(ALLOC_LAST_SIZE)=n;MEM32(ALLOC_LAST_BUCKET)=slot;MEM32(g_esp+4)=n;
  assert(plan_alloc(n,&p));compare(&p,ALLOC_LIFTED);
 }
 reset();assert(!plan_alloc(0x8001,&p));assert(!plan_alloc(9,&p));
 MEM32(ALLOC_HEADS)=0x1200100;MEM32(0x300+ALLOC_OWNER_OFFSET)=0;assert(!plan_alloc(1,&p));
 reset();MEM32(ALLOC_BASE)=0;assert(!plan_alloc(1,&p));assert(!plan_free(0,&p));
 reset();MEM32(g_esp+4)=0;assert(plan_free(0,&p));compare(&p,FREE_LIFTED);
 const uint32_t ptrs[]={0x1200000,0x1200100,0x1300000};
 for(unsigned i=0;i<sizeof ptrs/sizeof *ptrs;++i) {
  reset();MEM32(g_esp+4)=ptrs[i];MEM32(ALLOC_FREES)=5;
  MEM8(ALLOC_REGION+((ptrs[i]-MEM32(ALLOC_BASE))>>20))=7;
  MEM32(ALLOC_HEADS+28)=0x1200300;
  assert(plan_free(ptrs[i],&p));compare(&p,FREE_LIFTED);
 }
 reset();MEM32(ALLOC_FREES)=0xfff;assert(!plan_free(0x1200100,&p));assert(MEM32(ALLOC_FREES)==0xfff);
 assert(!plan_free(0x11fffff,&p));assert(!plan_free(0x21200001,&p));
 MEM32(0x300+ALLOC_OWNER_OFFSET)=0;assert(!plan_free(0x1200100,&p));
 assert(!legacy_allocator_valid());
 /*SIGNATURE_FIXTURE*/
 assert(legacy_allocator_valid());
 MEM8(ALLOC_ENTRY)^=1;assert(!legacy_allocator_valid());
 puts("PASS legacy allocator: actual lifted register/flag/memory exits, cached/ordinary sizes, NULL, boundaries and fallback-before-write");
}
'''


class LegacyPerfKernelsTest(unittest.TestCase):
    def test_transformed_reference_flags(self):
        # These host readers are absent from the whole-program guest summary.
        # Check the real build's root selection and transform, not canonical C alone.
        for edition in ('vanilla', 'hof'):
            proto = reference_protocol(edition)
            names = native_overrides(edition, ('sub_00CF8C20', 'sub_00CF96C0',
                                                'sub_008791F0', 'sub_00879240'))
            found = set()
            for path in (ROOT / 'generated' / edition / 'game-x86').glob('game_*.c'):
                text = path.read_text()
                for name in set(names) - found:
                    marker = 'void ' + name + '(void) {'
                    if marker not in text:
                        continue
                    body = function(text, marker)
                    lifted = body.replace(name + '(void)', name + '_lifted(void)', 1).encode()
                    transformed = apply_protocol(lifted, proto, 'game')
                    self.assertIn(name, proto.flags_out)
                    count = lifted.count(b'RECOMP_FLAGS_OUT();')
                    self.assertGreater(count, 0)
                    self.assertEqual(count, transformed.count(b'RECOMP_FLAGS_OUT();'))
                    found.add(name)
            self.assertEqual(found, set(names))

    def test_relight_instruction_contract(self):
        def instructions(folder, name):
            for path in folder.glob('game_*.c'):
                text = path.read_text()
                if 'void ' + name + '(void) {' not in text:
                    continue
                body = function(text, 'void ' + name + '(void) {')
                asm = re.findall(r'/\* 0x[0-9A-Fa-f]+: (.*?) \*/', body)
                return [re.sub(r'0x[0-9a-fA-F]+',
                               lambda m: '<address>' if int(m[0], 16) >= 0x400000 else m[0], x)
                        for x in asm]
            self.fail('missing generated function: ' + name)

        for original in ('sub_00CF8C20', 'sub_00CF96C0'):
            toe = instructions(ROOT / 'generated/game-x86', original)
            self.assertGreater(len(toe), 50)
            for edition in ('vanilla', 'hof'):
                mapped, = native_overrides(edition, (original,))
                self.assertEqual(toe, instructions(ROOT / 'generated' / edition / 'game-x86', mapped))

    def test_ai_score_window(self):
        for edition, cleanup in (('vanilla', 16), ('hof', 20)):
            with self.subTest(edition=edition):
                path, _ = adapt_host_source(ROOT / 'android/host/ai_eval_cache.c',
                                             ROOT / 'build/tests/legacy_perf' / edition, edition)
                source = path.read_text().replace('#include "host.h"', '').replace('#include <unistd.h>', '')
                score, = native_overrides(edition, ('sub_00BFC2A0',))
                header = HARNESS[:HARNESS.index('/*LIFTED*/')]
                header += '\n#define HOMM5_EDITION "' + edition + '"\n'
                header += r'''
typedef int pid_t;
typedef void (*void_fn)(void);
static int current_thread=1, score_calls, ability_calls, score_action, hook_calls;
static uint32_t ability_value=0x12340001;
static int gettid(void) {return current_thread;}
#define CLOCK_MONOTONIC 1
static int clock_gettime(int id,struct timespec *t) {(void)id;t->tv_sec=0;t->tv_nsec=0;return 0;}
static void ability_original(void);
static void_fn void_dispatch_find(uint32_t a) {(void)a;return ability_original;}
static void void_dispatch_add(uint32_t a,void_fn fn) {(void)a;(void)fn;++hook_calls;}
'''
                body = r'''
static void ability_original(void) {
 ++ability_calls;g_eax=ability_value;g_ecx=0x87654321;g_edx=0xabcdef01;g_esp+=8;
}
static void query(void) {
 g_ecx=0x2000;g_esp=0xff00;MEM32(g_esp)=0x777777;MEM32(g_esp+4)=52;
 has_ability();assert(g_eax==ability_value && g_ecx==0x87654321 && g_edx==0xabcdef01 && g_esp==0xff08);
}
void SCORE_lifted(void) {
 ++score_calls;uint32_t esp=g_esp;
 if(score_action) {query();query();}
 g_esp=esp+CLEANUP;
}
int main(void) {
 mode=1;original_has_ability=ability_original;score_action=1;g_esp=0x10000;
 SCORE();assert(score_calls==1 && ability_calls==1 && stats.hits==1 && !eval_depth && g_esp==0x10000+CLEANUP);
 ability_value=0x12340000; // changed effects/death/address reuse between scores
 g_esp=0x10000;SCORE();assert(ability_calls==2 && stats.hits==2); // fresh generation
 mode=2;g_esp=0x10000;SCORE();assert(ability_calls==4 && !stats.mismatches);
 current_thread=2;eval_depth=1;eval_thread=1;eval_esp=0x10000;g_esp=0x10000;
 SCORE();assert(ability_calls==6 && eval_depth==1); // other thread never memoizes
 current_thread=1;g_esp=0x10000;g_ecx=0x2000;MEM32(g_esp+4)=52;has_ability();assert(!eval_depth);
 /*SIGNATURE_FIXTURE*/
 assert(legacy_ai_valid());MEM8(HAS_ABILITY_THUNK)^=1;assert(!legacy_ai_valid());
 mode=0;score_action=0;g_esp=0x10000;SCORE();assert(mode==-1 && score_calls==5); // bad prologue fallback
 /*HOF_GATE*/
 puts("PASS legacy AI: score ABI, per-score generations, positive hits/checks, thread/unwind guards, bad signature fallback");
}
'''
                body = body.replace('SCORE', score).replace('CLEANUP', str(cleanup))
                if edition == 'hof':
                    # The synthetic checks above validate mechanics only. Production
                    # must remain off even with a valid signature and check requested.
                    body = body.replace('/*HOF_GATE*/', r'''
 MEM8(HAS_ABILITY_THUNK)^=1;assert(legacy_ai_valid());
 mode=0;eval_depth=0;g_esp=0x10000;uint64_t before=stats.evals;
 SCORE();assert(mode==-1 && !hook_calls && stats.evals==before && g_esp==0x10000+CLEANUP);
'''.replace('SCORE', score).replace('CLEANUP', str(cleanup)))
                thunk, = native_overrides(edition, ('sub_008AECE0',))
                body = body.replace('/*SIGNATURE_FIXTURE*/', signature_fixture(
                    edition, [(int(score[4:], 16), 8), (int(thunk[4:], 16), 8)]))
                compile_probe('legacy_ai_' + edition, header + source + body, {}, compiler_override=COMPILER,
                              extra_flags=('/clang:-Wno-unused-variable', '/clang:-Wno-unused-function'))

    def test_allocator_differential(self):
        for edition in ('vanilla', 'hof'):
            with self.subTest(edition=edition):
                alloc, free = native_overrides(edition, ('sub_008791F0', 'sub_00879240'))
                names = {alloc, free}
                bodies = {}
                for path in (ROOT / 'generated' / edition / 'game-x86').glob('game_*.c'):
                    text = path.read_text()
                    for name in names - bodies.keys():
                        if 'void ' + name + '(void) {' in text:
                            bodies[name] = function(text, 'void ' + name + '(void) {')
                self.assertEqual(set(bodies), names)
                native_path, _ = adapt_host_source(ROOT / 'android/host/alloc_native.c',
                                                  ROOT / 'build/tests/legacy_perf' / edition, edition)
                native = native_path.read_text().replace('#include "host.h"', '').replace('#include <unistd.h>', '')
                lifted = '\n'.join(bodies.values())
                for name in names:
                    lifted = lifted.replace('void ' + name + '(void)', 'void ' + name + '_lifted(void)')
                lifted = apply_protocol(lifted.encode(), reference_protocol(edition), 'game').decode()
                harness = HARNESS.replace('/*LIFTED*/', lifted).replace('/*NATIVE*/', native)
                harness = harness.replace('ALLOC_LIFTED', alloc + '_lifted').replace('FREE_LIFTED', free + '_lifted')
                addresses = load_contract(edition)['addresses']
                fixture = signature_fixture(edition, [(int(addresses[a], 16), count) for a, count in
                    [('008791F0', 5), ('00879240', 5), ('00878FD0', 18), ('008790B0', 16)]])
                harness = harness.replace('/*SIGNATURE_FIXTURE*/', fixture)
                harness = harness.replace('ALLOC_ENTRY', '0x' + alloc[4:] + 'u')
                compile_probe('legacy_allocator_' + edition, harness, {}, compiler_override=COMPILER,
                              extra_flags=('/clang:-Wno-unused-variable', '/clang:-Wno-unused-function',
                                           '/clang:-Wno-unused-label', '/clang:-Wno-self-assign'))
                selected = native_overrides(edition, edition_native_overrides(edition))
                self.assertIn(alloc, selected)
                self.assertIn(free, selected)


if __name__ == '__main__':
    unittest.main()
