"""Execute real VM slab code: protections, query/free/reuse, ownership and pressure."""
import re
import unittest
from test_static_tls import ROOT, compile_probe
from test_vm_pressure import HARNESS

SUPPORT = r'''
static uint8_t file_bytes[4u<<20];
static unsigned alias_maps,alias_resets,duplicate_calls,close_calls;
static int fail_alias;
static void *mmap(void *p,size_t n,int prot,int flags,int fd,off_t offset){
 if(prot==PROT_READ&&fd>=0){
  assert(blocking&&!vm_locked&&fd==9);++alias_maps;
  if(fail_alias){--fail_alias;errno=ENOMEM;return MAP_FAILED;}
  assert((uint64_t)offset+n<=sizeof file_bytes);memcpy(p,file_bytes+offset,n);
  memset(cpu_protect+((uint8_t*)p-memory)/4096,PROT_READ,n/4096);return p;
 }
 if(flags&MAP_FIXED)++alias_resets;
 if(prot==(PROT_READ|PROT_WRITE)&&(flags&MAP_ANONYMOUS)){
  assert(vm_locked&&!blocking);
  void *result=original_mmap(p,n,PROT_NONE,flags,fd,offset);
  if(result!=MAP_FAILED)memset(cpu_protect+((uint8_t*)p-memory)/4096,prot,n/4096);
  return result;
 }
 return original_mmap(p,n,prot,flags,fd,offset);
}
'''

MAIN = r'''
static void check_unpublished(void){
 int found=0;
 for(unsigned i=0;i<FILE_VIEW_SLOTS;++i)if(file_views[i].live==2){
  ++found;uint32_t p=file_views[i].base;
  assert(!void_vm_readable(p,1)&&page_state[p/4096]==ST_FREE);
  assert(!void_vm_alloc(p,4096,MEM_RESERVE_|MEM_COMMIT_,PAGE_READWRITE_));
 }
 assert(found==1&&duplicate_calls>close_calls);
}
int main(void){
 for(unsigned ps=4096;ps<=16384;ps*=4){
  page_size=ps;host_pages=ps/4096;
  memset(page_state,0,sizeof page_state);memset(page_protect,0,sizeof page_protect);
  memset(page_alloc,0,sizeof page_alloc);memset(granule_used,0,sizeof granule_used);
  memset(file_views,0,sizeof file_views);memset(cpu_protect,0,sizeof cpu_protect);
  assert(void_guest_reserve());
  for(unsigned i=0;i<sizeof file_bytes;++i)file_bytes[i]=(uint8_t)(i*13+i/4096);
  uint32_t info=void_vm_alloc(0x900000,4096,0x3000,PAGE_READWRITE_);assert(info);
  during_release=check_unpublished;
  uint32_t a=void_vm_cached_file_view(9,0,1041,7);assert(a&&void_vm_readable(a,1041)&&!void_vm_writable(a,1));
  assert(!memcmp(GPTR(a),file_bytes,1041));
  assert(void_vm_query(a,info)==28&&MEM32(info+4)==a&&MEM32(info+8)==PAGE_READWRITE_&&MEM32(info+20)==PAGE_READONLY_&&MEM32(info+24)==MEM_PRIVATE_);
  unsigned maps=alias_maps,protects=protect_calls,resets=alias_resets,sections=releases;
  assert(void_vm_unmap_file(a)&&!void_vm_readable(a,1));
  assert(!void_vm_unmap_file(a));
  assert(void_vm_query(a,info)==28&&MEM32(info+16)==0x10000&&MEM32(info+4)==0);
  assert(!void_vm_protect(a,4096,PAGE_READWRITE_,NULL));
  uint32_t b=void_vm_cached_file_view(9,0,4097,7);
  assert(b==a&&!memcmp(GPTR(b),file_bytes,4097));
  assert(alias_maps==maps&&protect_calls==protects&&alias_resets==resets&&releases==sections);
  uint32_t c=void_vm_cached_file_view(9,0,4097,7);assert(c&&c!=b);
  assert(void_vm_unmap_file(b)&&!memcmp(GPTR(c),file_bytes,4097));
  assert(void_vm_unmap_file(c));
  /* Exact ordinary allocations evict retired aliases and start zeroed. */
  assert(void_vm_alloc(a,65536,0x3000,PAGE_READWRITE_)==a);
  for(unsigned i=0;i<65536;++i)assert(!MEM8(a+i));
  assert(void_vm_free(a,0,MEM_RELEASE_));
  /* Protection changes/COW content are never reused as clean archive bytes. */
  a=void_vm_cached_file_view(9,65536,70000,8);assert(a);uint32_t old;
  fail_remap=1;
  assert(!void_vm_protect(a,4096,PAGE_READWRITE_,&old)&&void_vm_readable(a,70000)&&!void_vm_writable(a,1));
  assert(!memcmp(GPTR(a),file_bytes+65536,70000));
  assert(void_vm_protect(a,4096,PAGE_READWRITE_,&old)&&old==PAGE_READONLY_);MEM8(a)^=0xFF;
  assert(void_vm_unmap_file(a));
  assert(void_vm_alloc(a,131072,0x3000,PAGE_READWRITE_)==a);
  for(unsigned i=0;i<131072;++i)assert(!MEM8(a+i));
  assert(void_vm_free(a,0,MEM_RELEASE_));
  a=void_vm_cached_file_view(9,65536,70000,8);assert(a&&!memcmp(GPTR(a),file_bytes+65536,70000));
  assert(void_vm_unmap_file(a));
  /* Decommit/recommit detaches file backing: committed bytes become zero. */
  a=void_vm_cached_file_view(9,65536,70000,8);assert(a);
  assert(void_vm_free(a,4096,MEM_DECOMMIT_));
  assert(void_vm_alloc(a,4096,MEM_COMMIT_,PAGE_READWRITE_)==a);
  for(unsigned i=0;i<4096;++i)assert(!MEM8(a+i));
  assert(!memcmp(GPTR(a+4096),file_bytes+65536+4096,70000-4096));
  assert(void_vm_unmap_file(a));
  fail_alias=1;assert(!void_vm_cached_file_view(9,131072,100,9));
  for(unsigned i=0;i<FILE_VIEW_SLOTS;++i)assert(file_views[i].live!=2);
  uint32_t live[FILE_VIEW_SLOTS];
  for(unsigned i=0;i<FILE_VIEW_SLOTS;++i){live[i]=void_vm_cached_file_view(9,(uint64_t)i*65536,123,100+i);assert(live[i]);
   for(unsigned j=0;j<i;++j)assert(live[i]!=live[j]);
   for(unsigned j=0;j<FILE_VIEW_SLOTS;++j)for(unsigned k=j+1;k<FILE_VIEW_SLOTS;++k)
    assert(!file_views[j].base||!file_views[k].base||file_views[j].base!=file_views[k].base);}
  assert(!void_vm_cached_file_view(9,0,123,999));
  for(unsigned i=0;i<FILE_VIEW_SLOTS;++i){assert(!memcmp(GPTR(live[i]),file_bytes+i*65536,123));assert(void_vm_unmap_file(live[i]));}
  unsigned oldest=0;
  for(unsigned i=1;i<FILE_VIEW_SLOTS;++i)if(file_views[i].age<file_views[oldest].age)oldest=i;
  file_view_slot previous=file_views[oldest];
  fail_duplicate=1;assert(!void_vm_cached_file_view(9,0,123,9999));
  assert(file_views[oldest].identity==previous.identity&&file_views[oldest].base==previous.base);
  maps=alias_maps;resets=alias_resets;
  a=void_vm_cached_file_view(9,previous.offset,123,previous.identity);assert(a==previous.base&&alias_maps==maps);
  assert(void_vm_unmap_file(a));
  a=void_vm_cached_file_view(9,0,123,9999);assert(a&&alias_maps==maps+1&&alias_resets==resets);
  assert(void_vm_unmap_file(a));
  assert(duplicate_calls==close_calls&&!vm_locked&&!blocking);
  assert(void_vm_free(info,0,MEM_RELEASE_));
 }
 puts("PASS cached file slabs: exact bytes/RO/query, no VM calls or copies on warm reuse, live alias isolation, ordinary zeroed allocations, protection invalidation, failure/pressure and 4/16-KiB hosts");
 return 0;
}
'''


class FileSlabsTest(unittest.TestCase):
    def test_vm_file_slabs(self):
        source=(ROOT / "android/host/memory.c").read_text()
        end=re.search(r"/\*\s*-+\s*heaps\s*\*/",source).start()
        vm=re.sub(r"^#include .*\n","",source[source.index("#define PAGES"):end],flags=re.M)
        harness=HARNESS[:HARNESS.index("int main(void)")]
        harness=harness.replace("#define MEM32(p)","#define MEM8(p) (*(uint8_t *)GPTR(p))\n#define MEM32(p)")
        harness=harness.replace("static int dup(int fd){return fd;}","static unsigned duplicate_calls,close_calls;static int fail_duplicate;\nstatic int dup(int fd){if(fail_duplicate){--fail_duplicate;return -1;}++duplicate_calls;return fd;}")
        harness=harness.replace("static int close(int fd){(void)fd;return 0;}","static int close(int fd){(void)fd;++close_calls;return 0;}")
        support=SUPPORT.replace("alias_resets,duplicate_calls,close_calls","alias_resets")
        harness=harness.replace("static void *mmap(","static void *original_mmap(")
        harness=harness.replace('#include "vm_actual.h"',support+'\n#include "vm_actual.h"')
        compile_probe("vm-file-slabs",harness+MAIN,{"vm_actual.h":vm},["/wd4505"])


if __name__ == "__main__":
    unittest.main()
