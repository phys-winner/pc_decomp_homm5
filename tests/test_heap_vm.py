"""Exercise real dlmalloc against the production guest VM, including unmaps."""
import unittest

from test_mmx_packed import CLANG
from test_static_tls import ROOT, compile_probe
from test_vm_pressure import HARNESS as VM_HARNESS


def harness(body):
    prefix = '#define WIN32_LEAN_AND_MEAN\n#include <windows.h>\n#undef GPTR\n'
    prefix += VM_HARNESS[:VM_HARNESS.index('#include "vm_actual.h"')]
    # Heap creation holds heap_lock while the allocator enters vm_lock.
    prefix = prefix.replace('assert(!vm_locked);last_error=error;', 'last_error=error;')
    prefix = prefix.replace('assert(!*p && !vm_locked);*p=vm_locked=1;', 'assert(!*p);*p=1;')
    prefix = prefix.replace('assert(*p && vm_locked);*p=vm_locked=0;', 'assert(*p);*p=0;')
    prefix = prefix.replace('static void void_log(const char *format,...){(void)format;}', r'''
static char log_text[16384];
static unsigned log_used,trap_lines;
static void void_log(const char *format,...) {
    va_list ap;va_start(ap,format);
    int n=vsnprintf(log_text+log_used,sizeof log_text-log_used,format,ap);va_end(ap);
    assert(n>=0 && (unsigned)n<sizeof log_text-log_used);
    if(strstr(log_text+log_used,"[heap] trap uses freed block"))++trap_lines;
    log_used+=(unsigned)n;
    assert(log_used+1<sizeof log_text);log_text[log_used++]='\n';log_text[log_used]=0;
}
''')
    prefix = '#include <stdarg.h>\n' + prefix
    prefix += r'''
#define GVA(p) ((uint32_t)((unsigned char *)(p)-memory))
static uint32_t g_cur_func,g_esp,g_eax,g_ecx,g_edx,g_ebx,g_esi,g_edi,g_ebp;
static const char *data_directory;
static const char *void_data_dir(void) {return data_directory;}
static int void_in_image(uint32_t va) {return va>=0x400000 && va<0x500000;}
static int pthread_mutex_trylock(int *p) {if(*p)return 1;return pthread_mutex_lock(p);}
'''
    return prefix + '\n#include "memory_actual.h"\nint main(void) {\n' + body + '\nreturn 0; }\n'


class HeapVmTest(unittest.TestCase):
    def probe(self, name, body, small_quarantine=False):
        source = (ROOT/'android/host/memory.c').read_text(encoding='utf-8')
        source = source[source.index('#define PAGES'):]
        source = source.replace('#include "../../reference/dlmalloc/malloc.c"',
                                '#include "'+(ROOT/'reference/dlmalloc/malloc.c').as_posix()+'"')
        if small_quarantine:
            source = source.replace('#define QUARANTINE_ENTRIES 65536u', '#define QUARANTINE_ENTRIES 4u')
            source = source.replace('#define QUARANTINE_BYTES (64u * 1024u * 1024u)', '#define QUARANTINE_BYTES 4096u')
        compile_probe(name, harness(body), {'memory_actual.h': source},
                      extra_flags=('/W0',), compiler_override=CLANG)

    def test_quarantine_poison_provenance_eviction_realloc_and_destroy(self):
        self.probe('heap-vm-quarantine', r'''
        page_size=4096;assert(void_guest_reserve());
        /* Enable the real cached file check using a flag in the private probe directory. */
        data_directory="build/tests/heap-vm-quarantine";
        FILE *flag=fopen("build/tests/heap-vm-quarantine/heap-quarantine","wb");assert(flag);fclose(flag);
        assert(heap_quarantine_enabled());
        assert(remove("build/tests/heap-vm-quarantine/heap-quarantine")==0);
        assert(heap_quarantine_enabled() && poison_page && quarantine);
        for(unsigned off=0;off<4096;off+=4)assert(MEM32(poison_page+off)==0x0BAD0000u+off);
        uint32_t heap=void_heap_create(0,0);assert(heap);
        g_esp=void_heap_alloc(heap,256,1);assert(g_esp);
        MEM32(g_esp)=0xDEADBEEF;MEM32(g_esp+4)=0x401020;MEM32(g_esp+12)=0x402030;
        g_cur_func=0x456789;
        uint32_t block=void_heap_alloc(heap,19,0);assert(block);
        assert(void_heap_free(heap,block) && !block_valid(heap,block));
        assert(quarantine_count==1 && quarantine_bytes==19 && quarantine[quarantine_head].caller==g_cur_func);
        assert(quarantine[quarantine_head].stack_count==2 && quarantine[quarantine_head].stack[0]==0x401020);
        for(unsigned off=0;off<16;off+=4)assert(MEM32(block+off)==poison_page);
        for(unsigned off=16;off<19;++off)assert(*GPTR(block+off)==0xCC);
        assert(!void_heap_free(heap,block) && quarantine_count==1);
        assert(strstr(log_text,"double free of freed block") && strstr(log_text,"freed by 00456789 stack 00401020 00402030"));
        for(unsigned i=0;i<5;++i){uint32_t b=void_heap_alloc(heap,20+i,0);assert(b && void_heap_free(heap,b));}
        assert(quarantine_count==4 && quarantine_bytes==21+22+23+24);
        uint32_t big=void_heap_alloc(heap,4000,0);assert(big && void_heap_free(heap,big));
        big=void_heap_alloc(heap,4000,0);assert(big && void_heap_free(heap,big));
        assert(quarantine_count==1 && quarantine_bytes==4000);
        uint32_t huge=void_heap_alloc(heap,4097,0);assert(huge && void_heap_free(heap,huge));
        assert(!quarantine_count && !quarantine_bytes);
        uint32_t original=void_heap_alloc(heap,64,0), barrier=void_heap_alloc(heap,128,0);
        assert(original && barrier);memset(GPTR(original),0x5A,64);
        uint32_t moved=void_heap_realloc(heap,original,2048,1,0);assert(moved && moved!=original);
        assert(quarantine_count==1 && quarantine[quarantine_head].block==original);
        for(unsigned i=0;i<2048;++i)assert(*GPTR(moved+i)==(i<64?0x5A:0));
        /* A crash while inside the ring must not deadlock. Then report direct
         * register and member references, including overflow/unreadable inputs. */
        g_eax=original;g_esi=barrier;MEM32(barrier+0x40)=original+8;g_edi=0xFFFFFFFEu;
        pthread_mutex_lock(&quarantine_lock);void_heap_quarantine_report();pthread_mutex_unlock(&quarantine_lock);
        assert(!trap_lines);
        void_heap_quarantine_report();
        assert(trap_lines==2 && strstr(log_text,"(eax): freed by 00456789") && strstr(log_text,"(esi/+0x40): freed by 00456789"));
        void_heap_quarantine_report();assert(trap_lines==2);
        uint32_t other=void_heap_create(0,0), other_block=void_heap_alloc(other,33,0);
        assert(other_block && void_heap_free(other,other_block));
        assert(void_heap_destroy(heap) && quarantine_count==1 && quarantine_bytes==33);
        assert(quarantine[quarantine_head].block==other_block);
        assert(void_heap_destroy(other) && !quarantine_count && !quarantine_bytes);
        puts("PASS quarantine: cached flag, poison slots/tail, first-free provenance, double free, count/byte eviction, oversized free, moved realloc preservation/zeroing, crash trylock and heap destruction");
        ''', small_quarantine=True)

    def test_destroy_merged_segments_and_outstanding_large_blocks(self):
        self.probe('heap-vm-destroy', r'''
        for (unsigned mode=0;mode<2;++mode) {
            page_size=mode?16384:4096;assert(void_guest_reserve());
            uint32_t baseline=void_vm_available();
            for (unsigned cycle=0;cycle<64;++cycle) {
                uint32_t heap=void_heap_create(0,0), blocks[8];assert(heap);
                for (unsigned i=0;i<8;++i) {
                    blocks[i]=void_heap_alloc(heap,200000,0);assert(blocks[i]);MEM32(blocks[i])=i;
                }
                for (unsigned i=0;i<8;++i) assert(MEM32(blocks[i])==i);
                assert(void_heap_destroy(heap) && void_vm_available()==baseline);
                heap=void_heap_create(0,0);assert(heap);
                uint32_t large=void_heap_alloc(heap,5u*1024*1024,0);assert(large);
                MEM32(large)=0x12345678;
                assert(void_heap_destroy(heap) && void_vm_available()==baseline);
            }
        }
        puts("PASS actual dlmalloc: 4/16-KiB VM, 128 merged-segment destroys and 128 outstanding 5-MiB block destroys, all guest granules reclaimed");
        ''')

    def test_trim_and_failed_unmap_preserve_neighbors_and_win32_rules(self):
        self.probe('heap-vm-trim', r'''
        for (unsigned mode=0;mode<2;++mode) {
            page_size=mode?16384:4096;assert(void_guest_reserve());
            uint32_t baseline=void_vm_available(), heap=void_heap_create(0,0), blocks[8];assert(heap);
            uint32_t barrier=void_vm_alloc(0,0x10000,MEM_RESERVE_|MEM_COMMIT_,PAGE_READWRITE_);assert(barrier);
            MEM32(barrier)=0xAABBCCDD;
            for(unsigned i=0;i<8;++i){blocks[i]=void_heap_alloc(heap,200000,0);assert(blocks[i]);}
            for(unsigned i=0;i<8;++i)assert(void_heap_free(heap,blocks[i]));
            mspace space=heap_space(heap);
            assert(mspace_trim(space,0) && mspace_footprint(space)==512u*1024);
            assert(baseline-void_vm_available()==mspace_footprint(space)+0x10000 && MEM32(barrier)==0xAABBCCDD);
            assert(void_heap_destroy(heap) && void_vm_free(barrier,0,MEM_RELEASE_) && void_vm_available()==baseline);

            uint32_t a=void_vm_alloc(0x400000,0x80000,MEM_RESERVE_|MEM_COMMIT_,PAGE_READWRITE_);
            uint32_t b=void_vm_alloc(0x480000,0x40000,MEM_RESERVE_|MEM_COMMIT_,PAGE_READWRITE_);
            assert(a==0x400000 && b==0x480000);MEM32(a)=0xABCDEF12;MEM32(b)=0x98765432;
            uint32_t used=void_vm_available();fail_remap=1;
            assert(guest_sys_free(GPTR(a+0x40000),0x40000)==-1);
            assert(void_vm_available()==used && page_alloc[(a+0x40000)/4096]==a/4096);
            assert(void_vm_writable(a+0x40000,4) && MEM32(a)==0xABCDEF12 && MEM32(b)==0x98765432);
            assert(guest_sys_free(GPTR(a+0x40000),0x40000)==0);
            assert(void_vm_available()==used+0x40000 && !void_vm_readable(a+0x40000,4));
            assert(page_alloc[a/4096]==a/4096 && MEM32(a)==0xABCDEF12 && MEM32(b)==0x98765432);
            assert(!void_vm_free(a+0x10000,0,MEM_RELEASE_));
            assert(guest_sys_free(GPTR(a),0x10000)==-1);
            assert(guest_sys_free(GPTR(a),0x80000)==-1);
            assert(guest_sys_free(GPTR(a),0)==-1 && guest_sys_free(GPTR(a),SIZE_MAX)==-1);
            assert(guest_sys_free(GPTR(a+1),0x10000)==-1);
            assert(guest_sys_free(GPTR(GUEST_THUNK_BASE),0x10000)==-1);
            assert(void_vm_free(a,0,MEM_RELEASE_) && void_vm_free(b,0,MEM_RELEASE_));
            assert(void_vm_available()==baseline);
        }
        puts("PASS actual dlmalloc trim, heap-only suffix release, remap-failure rollback, adjacent data and public MEM_RELEASE rules on 4/16-KiB VM");
        ''')


if __name__ == '__main__':
    unittest.main()
