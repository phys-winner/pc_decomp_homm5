"""Checker-only ToE allocator roots, including the pending builder integration patch.

Until that patch is merged, load its exact helper from the worker artifact; after
integration test the build's function directly. Release references stay unchanged.
"""
import importlib.util
import re
import sys
import unittest
from test_static_tls import ROOT, compile_probe
from test_legacy_perf_kernels import HARNESS
from test_d3d_lifecycle import function
sys.path.insert(0,str(ROOT/'tools'))
import build_android as builder


def transform():
 if hasattr(builder,'allocator_check_references'):return builder.allocator_check_references
 path=ROOT/'build/relay-gen63/p2h/integration.py'
 spec=importlib.util.spec_from_file_location('pending_allocator_integration',path)
 module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
 return module.allocator_check_references


class AllocatorCheckerTest(unittest.TestCase):
 def references(self):
  builder.configure_edition('toe');builder.PGO_USE=True
  from port_patches import native_overrides
  builder.ACTIVE_NATIVE_OVERRIDES=native_overrides('toe',builder.edition_native_overrides('toe'))
  builder.OUT=ROOT/'build/tests/allocator-checker/prepared'
  path,_=builder.override_source(ROOT/'generated/game-x86/game_0354.c',True)
  text=path.read_bytes()
  # A merged patch already appends the clones. Extract canonical references so
  # this check is identical on either side of the integration boundary.
  bodies=b'\n'.join(function(text.decode(),'void sub_'+n+'_lifted(void) {').encode() for n in ('008791F0','00879240'))+b'\n'
  changed=transform()(bodies,'toe',module='game')
  self.assertTrue(changed.startswith(bodies));self.assertEqual(transform()(bodies,'hof',module='game'),bodies)
  self.assertEqual(transform()(bodies,'vanilla',module='game'),bodies)
  self.assertEqual(transform()(bodies,'toe',module='msvcr71'),bodies)
  for n in ('008791F0','00879240'):
   original=function(bodies.decode(),'void sub_'+n+'_lifted(void) {')
   clone=function(changed.decode(),'void sub_'+n+'_checkref(void) {')
   self.assertEqual(original.count('RECOMP_FLAGS_OUT();'),0)
   self.assertGreaterEqual(clone.count('RECOMP_FLAGS_OUT();'),5)
   self.assertEqual(clone.count('RECOMP_FLAGS_OUT();'),clone.count('RECOMP_EXIT_P('))
  return changed.decode()

 def test_reference_publication(self):
  refs=self.references()
  # The host harness supplies an aborting CALL_P model: these accepted fast
  # paths must never allocate/refill/drain. All planned registers/flags/writes
  # are checked against the actual fused guest body, not a copied flag model.
  native=(ROOT/'android/host/alloc_native.c').read_text().replace('#include "host.h"','').replace('#include <unistd.h>','')
  fixture=HARNESS.replace('/*LIFTED*/',refs).replace('/*NATIVE*/',native)
  fixture=fixture.replace('ALLOC_LIFTED','sub_008791F0_checkref').replace('FREE_LIFTED','sub_00879240_checkref')
  fixture=fixture[:fixture.index(' assert(!legacy_allocator_valid());')]+r'''
 /* Prove ordinary release references retain the caller flags, while checker
  * mode obtains real flags and still compares them (it never hides diffs). */
 reset();MEM32(ALLOC_HEADS)=0x1200100;MEM32(0x1200100)=0x1200200;MEM32(g_esp+4)=1;
 g_flag_k=FK_CMP;g_flag_a=0x1234;g_flag_b=0x5678;g_flag_cf=1;
 sub_008791F0_lifted();assert(g_flag_k==FK_CMP&&g_flag_a==0x1234&&g_flag_b==0x5678&&g_flag_cf==1);
 reset();MEM32(ALLOC_HEADS)=0x1200100;MEM32(0x1200100)=0x1200200;MEM32(g_esp+4)=1;
 g_flag_k=FK_CMP;g_flag_a=0x1234;g_flag_b=0x5678;g_flag_cf=1;mode=2;
 uint64_t before=stats.flag_diffs;sub_008791F0();assert(stats.flag_diffs==before&&!stats.mismatches);
 reset();MEM32(g_esp+4)=0;mode=2;sub_00879240();assert(!stats.flag_diffs&&!stats.mismatches);
 reset();MEM32(ALLOC_HEADS)=0x1200100;MEM32(g_esp+4)=1;assert(plan_alloc(1,&p));p.fa^=1;
 check(&p,g_esp,sub_008791F0_lifted,"deliberately wrong flags",1);assert(stats.flag_diffs==1);
 puts("PASS ToE checker-only allocator exit flags: fused reference fast A/B, size boundaries, NULL/free, release flag masks unchanged, corrupt plan detected");
}
'''
  # New clone declarations deliberately use a GNU weak attribute; clang-cl
  # supports it while the simple MSVC fixture compiler accepts __declspec.
  fixture=fixture.replace('__attribute__((weak))','').replace('__attribute__((no_profile_instrument_function,noinline))','')
  compile_probe('allocator-checker',fixture,{},['/wd4102','/wd4189','/wd4505','/wd4702'])

if __name__=='__main__':unittest.main()
