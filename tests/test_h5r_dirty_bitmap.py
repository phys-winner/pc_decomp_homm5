"""Differential execution of frozen byte pages and production hierarchical bits."""
import hashlib
import re
import unittest

from test_d3d_lifecycle import function
from test_static_tls import ROOT, compile_probe
from h5r_dirty_helpers import BUILTINS


def bodies(source, prefix, bitmap):
    signatures = ['static void buffer_destroy(', 'uint32_t h5r_buffer_create(']
    if bitmap:
        signatures += ['static uint32_t buffer_page_words(', 'static uint64_t buffer_page_mask(']
    signatures += ['static void buffer_dirty_pages(']
    if bitmap:
        signatures += ['static uint32_t buffer_next_page(', 'static uint32_t buffer_consume_run(']
    signatures += ['static void buffer_flush_all(', 'void h5r_buffer_flush(',
                   'static void buffer_pages_start(', 'void h5r_buffer_mark(',
                   'COM_METHOD(buf, Lock,', 'COM_METHOD(buf, Unlock,']
    text = '\n'.join(function(source, sig) for sig in signatures)
    names = set(re.findall(r'\b(?:buffer_\w+|h5r_buffer_\w+|vbuffer_class|ibuffer_class|buf)\b', text))
    names -= {'buffer_create', 'buffer_destroy', 'buffer_write'}  # backend members
    # These two also name local functions, so rename their declarations only.
    for name in sorted(names, key=len, reverse=True):
        text = re.sub(r'\b' + name + r'\b', prefix + name, text)
    text = text.replace('static void buffer_destroy(', 'static void '+prefix+'buffer_destroy(')
    text = text.replace('= buffer_destroy;', '= '+prefix+'buffer_destroy;')
    return text.replace('h5r_buffer *', prefix+'buffer *').replace('(h5r_buffer *)', '('+prefix+'buffer *)')


HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#undef GPTR
#undef THIS_
#define H5R_LOG(...) ((void)0)
#define BUFFER_PAGE_SIZE 4096u
#define D3DLOCK_READONLY 0x10u
#define D3DLOCK_NOOVERWRITE 0x1000u
#define D3DLOCK_DISCARD 0x2000u
#define D3DUSAGE_DYNAMIC 0x200u
enum {H5R_WRITE_DISCARD,H5R_WRITE_NOOVERWRITE,H5R_WRITE_PLAIN};
enum {D3D_OK=0,D3DERR_INVALIDCALL=1};
typedef struct void_com_object {void (*destroy)(struct void_com_object *);} void_com_object;
typedef struct h5r_device h5r_device;
typedef struct common_buffer {
    void_com_object com; h5r_device *dev; int index;
    uint32_t size,usage,pool,format,shadow; int locks;
    uint32_t dirty_lo,dirty_hi; void *dirty_pages;
    uint32_t page_count,dirty_page_count; int discard_pending,overwrite_pending,span_tracked;
    uint8_t *mirror; void *backend;
} common_buffer;
typedef struct old_buffer {
    void_com_object com; h5r_device *dev; int index;
    uint32_t size,usage,pool,format,shadow; int locks;
    uint32_t dirty_lo,dirty_hi; uint8_t *dirty_pages;
    uint32_t page_count,dirty_page_count; int discard_pending,overwrite_pending,span_tracked;
    uint8_t *mirror; void *backend;
} old_buffer;
typedef struct new_buffer {
    void_com_object com; h5r_device *dev; int index;
    uint32_t size,usage,pool,format,shadow; int locks;
    uint32_t dirty_lo,dirty_hi; uint64_t *dirty_pages;
    uint32_t page_count,dirty_page_count,page_size,serial,stamp,*page_stamps; int discard_pending,overwrite_pending,span_tracked;
    uint8_t *mirror; void *backend;
} new_buffer;
enum {H5R_PAGED_LEAST=16384,H5R_STAMP_PAGE=4096};
static const uint32_t new_h5r_buffer_page=4096;
typedef struct backend {
    void *(*buffer_create)(h5r_device *,void *);
    void (*buffer_destroy)(h5r_device *,void *);
    void (*buffer_write)(h5r_device *,void *,uint32_t,uint32_t,const void *,int);
    void (*clear)(h5r_device *,unsigned,void *,unsigned,unsigned,float,unsigned);
} backend;
struct h5r_device {
    const backend *be; unsigned frame,pool_discards,pp[14]; int st; void *backbuffer;
    uint64_t upload_bytes,upload_pool;
};
static h5r_device *h5r_dev,*current_device;
static uint8_t guest_memory[6502*4096+4096],old_gpu[6502*4096],new_gpu[6502*4096];
#define GPTR(p) (guest_memory+(p))
#define MEM32(p) (*(uint32_t *)GPTR(p))
static uint32_t args[5];
#define ARG(i) args[i]
#define THIS_ 1u
static void *current_buffer,*wrapped;
static int fail_alloc,fail_shadow,fail_backend,phase,benchmark;
static unsigned allocated,destroyed,checks,trace_n,trace_at;
static int h5r_pool_locking,h5r_pool_mode;
static void *test_calloc(size_t n,size_t size) {
    if (fail_alloc) {fail_alloc=0;return NULL;} return calloc(n,size);
}
static uint32_t void_galloc(uint32_t size) {(void)size;return fail_shadow?0:4096;}
static void void_gfree(uint32_t p) {assert(p==4096);}
static uint32_t void_com_wrap(void_com_object *o,void *cls,int unused) {
    (void)cls;(void)unused;wrapped=o;return 1;
}
static void *void_com_host(uint32_t p) {(void)p;return current_buffer;}
static int old_vbuffer_class,old_ibuffer_class,new_vbuffer_class,new_ibuffer_class;
typedef struct {unsigned kind,mode,at,size;} event;
static event trace[14000];
static void record(unsigned kind,int mode,uint32_t at,uint32_t size) {
    if (benchmark) return;
    event e={kind,(unsigned)mode,at,size};
    if (!phase) {assert(trace_n<14000);trace[trace_n++]=e;}
    else {assert(trace_at<trace_n);assert(!memcmp(&e,&trace[trace_at++],sizeof e));}
}
static void *create_backend(h5r_device *d,void *ptr) {
    (void)d;(void)ptr;if (fail_backend)return NULL;++allocated;return (void *)1;
}
static void destroy_backend(h5r_device *d,void *ptr) {(void)d;(void)ptr;++destroyed;}
static void write_backend(h5r_device *d,void *ptr,uint32_t at,uint32_t size,const void *data,int mode) {
    (void)d; common_buffer *b=ptr;assert(at<=b->size && size<=b->size-at);
    record(0,mode,at,size);if (benchmark) return;
    uint8_t *gpu=phase?new_gpu:old_gpu;
    if (mode==H5R_WRITE_DISCARD) memset(gpu,0xCD,b->size);
    if (size) {
        assert(data==GPTR(b->shadow)+at);
        if (phase) assert(!memcmp(old_gpu+at,data,size));
        memcpy(gpu+at,data,size);
    }
}
static void h5r_pool_uploaded(void *ptr,uint32_t at,uint32_t size) {(void)ptr;record(1,0,at,size);}
static void clear_backend(h5r_device *d,unsigned n,void *r,unsigned f,unsigned c,float z,unsigned s) {
    (void)d;(void)n;(void)r;(void)f;(void)c;(void)z;(void)s;
}
static const backend be={create_backend,destroy_backend,write_backend,clear_backend};
#define COM_METHOD(a,b,n) static uint32_t a##_##b(void)
#define calloc test_calloc
#define BUF ((old_buffer *)current_buffer)
#include "old.h"
#undef BUF
#define BUF ((new_buffer *)current_buffer)
#include "new.h"
#undef BUF
#undef calloc
#define DEV current_device
#define void_log(...) ((void)0)
static void make_backbuffer(h5r_device *d) {(void)d;}
static void h5r_state_release(int *s) {*s=0;}
static void default_state(h5r_device *d,int *s) {(void)d;*s=0;}
static void set_default_viewport(h5r_device *d,void *b) {(void)d;(void)b;}
static void shadow_sync(h5r_device *d) {(void)d;}
#include "reset.h"
static uint32_t rng=0x9E3779B9u;
static uint32_t random32(void) {rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng;}
static void equal(old_buffer *a,new_buffer *b) {
    assert(a->size==b->size && a->locks==b->locks && a->shadow==b->shadow);
    assert(a->usage==b->usage && a->index==b->index && a->pool==b->pool && a->format==b->format);
    assert(a->backend==b->backend && a->mirror==b->mirror);
    assert(a->dirty_lo==b->dirty_lo && a->dirty_hi==b->dirty_hi);
    assert(a->discard_pending==b->discard_pending && a->overwrite_pending==b->overwrite_pending);
    assert(a->span_tracked==b->span_tracked && a->page_count==b->page_count);
    assert(a->dirty_page_count==b->dirty_page_count && !!a->dirty_pages==!!b->dirty_pages);
    assert(a->dev->upload_bytes==b->dev->upload_bytes && a->dev->upload_pool==b->dev->upload_pool);
    assert(a->dev->pool_discards==b->dev->pool_discards && trace_at==trace_n);
    if(a->dirty_pages) {
        uint32_t count=0;
        for(uint32_t i=0;i<a->page_count;++i) {
            unsigned bit=(unsigned)((b->dirty_pages[i/64]>>(i%64))&1);
            assert(a->dirty_pages[i]==bit);count+=bit;
        }
        assert(count==b->dirty_page_count);
        uint32_t words=(b->page_count+63)/64;
        for(uint32_t i=0;i<words;++i)
            assert(((b->dirty_pages[words+i/64]>>(i%64))&1)==!!b->dirty_pages[i]);
    }
    ++checks;trace_at=trace_n=0;
}
static void cases(uint32_t size,int fallback) {
    h5r_device da={0},db={0};da.be=db.be=&be;
    uint32_t usage=random32()&D3DUSAGE_DYNAMIC;int index=(int)(random32()&1);
    phase=0;assert(old_h5r_buffer_create(&da,index,size,usage,102,0));old_buffer *a=wrapped;
    phase=1;assert(new_h5r_buffer_create(&db,index,size,usage,102,0));new_buffer *b=wrapped;
    memset(old_gpu,0,size);memset(new_gpu,0,size);memset(GPTR(4096),0,size);
    for(unsigned step=0;step<600;++step) {
        unsigned op=step<4?step:random32()%11;
        uint32_t lo=random32()%(size+1),hi=random32()%(size+1);if(lo>hi){uint32_t t=lo;lo=hi;hi=t;}
        if(step%17==0){lo=0;hi=size;}
        if(step%23==0)hi=UINT32_MAX;
        unsigned flags_table[]={0,D3DLOCK_READONLY,D3DLOCK_NOOVERWRITE,D3DLOCK_DISCARD,
            D3DLOCK_READONLY|D3DLOCK_DISCARD,D3DLOCK_NOOVERWRITE|D3DLOCK_DISCARD,
            D3DLOCK_READONLY|D3DLOCK_NOOVERWRITE,D3DLOCK_READONLY|D3DLOCK_NOOVERWRITE|D3DLOCK_DISCARD,0x80000000u};
        args[1]=step%7?lo:0;args[2]=step%7?hi-lo:0;args[3]=64;
        args[4]=step==0?D3DLOCK_NOOVERWRITE:flags_table[random32()%9];
        h5r_pool_locking=(int)(random32()&1);h5r_pool_mode=(int)(random32()%3);
        uint32_t ra=0,rb=0,out=0;
        for(phase=0;phase<2;++phase) {
            current_buffer=phase?(void *)b:(void *)a;current_device=phase?&db:&da;
            fail_alloc=fallback;
            switch(op) {
            case 0:case 4:case 7:
                if(phase)rb=new_buf_Lock();else ra=old_buf_Lock();
                if(phase)assert(out==MEM32(64));else out=MEM32(64);break;
            case 1:case 5:
                if(phase)new_h5r_buffer_mark(b,lo,hi);else old_h5r_buffer_mark(a,lo,hi);break;
            case 2:case 6:case 8:
                if(phase)new_h5r_buffer_flush(b,lo,hi);else old_h5r_buffer_flush(a,lo,hi);break;
            case 3:
                if(phase)rb=new_buf_Unlock();else ra=old_buf_Unlock();break;
            case 10:
                if(phase)new_buffer_pages_start(b);else old_buffer_pages_start(a);break;
            default:
                args[1]=128; if(phase)rb=dev_Reset();else ra=dev_Reset();break;
            }
            fail_alloc=0;
        }
        assert(ra==rb);equal(a,b);
        if(size)GPTR(4096)[random32()%size]=(uint8_t)random32();
    }
    phase=0;old_h5r_buffer_flush(a,0,size);phase=1;new_h5r_buffer_flush(b,0,size);equal(a,b);
    assert(!memcmp(old_gpu,new_gpu,size));
    h5r_dev=&da;old_buffer_destroy(&a->com);h5r_dev=&db;new_buffer_destroy(&b->com);
}
static void boundaries(void) {
    h5r_device da={0},db={0};da.be=db.be=&be;
    uint32_t size=6501*4096+17;
    phase=0;assert(old_h5r_buffer_create(&da,0,size,D3DUSAGE_DYNAMIC,0,0));old_buffer *a=wrapped;
    phase=1;assert(new_h5r_buffer_create(&db,0,size,D3DUSAGE_DYNAMIC,0,0));new_buffer *b=wrapped;
    old_buffer_pages_start(a);new_buffer_pages_start(b);
    memset(old_gpu,0,size);memset(new_gpu,0,size);
    unsigned pages[]={0,1,62,63,64,65,66,4094,4095,4096,4097,6500,6501};
    for(unsigned i=0;i<sizeof pages/sizeof *pages;++i) {
        uint32_t at=pages[i]*4096;
        GPTR(4096)[at]=(uint8_t)(i+1);
        old_h5r_buffer_mark(a,at,at+1);new_h5r_buffer_mark(b,at,at+1);equal(a,b);
    }
    a->discard_pending=b->discard_pending=1;
    unsigned ranges[][2]={{2,62},{62,64},{65,67},{4095,4096},{4096,4098},{6501,6502},{0,6502}};
    for(unsigned i=0;i<sizeof ranges/sizeof *ranges;++i) {
        uint32_t lo=ranges[i][0]*4096+1,hi=ranges[i][1]*4096;
        if(i==6)lo=0;
        phase=0;old_h5r_buffer_flush(a,lo,hi);phase=1;new_h5r_buffer_flush(b,lo,hi);equal(a,b);
    }
    assert(!a->dirty_page_count && !memcmp(old_gpu,new_gpu,size));
    h5r_dev=&da;old_buffer_destroy(&a->com);h5r_dev=&db;new_buffer_destroy(&b->com);
}
static double now_ms(void) {
    LARGE_INTEGER ticks,freq;QueryPerformanceCounter(&ticks);QueryPerformanceFrequency(&freq);
    return (double)ticks.QuadPart*1000.0/(double)freq.QuadPart;
}
static double bench(int newer,int whole) {
    h5r_device d={0};d.be=&be;
    old_buffer a={0};new_buffer b={0};a.dev=b.dev=&d;a.size=b.size=26625280u; /* The recorded pool: 6501 pages, last page 1280 bytes. */
    a.shadow=b.shadow=4096;a.dirty_lo=b.dirty_lo=UINT32_MAX;
    old_buffer_pages_start(&a);new_buffer_pages_start(&b);
    benchmark=1;double t=now_ms();
    for(unsigned frame=0;frame<500;++frame)for(unsigned draw=0;draw<286;++draw) {
        for(unsigned j=0;j<1u+(draw<44);++j) {
            uint32_t lo=((frame*73+draw*211+j*19)%6501)*4096,hi=lo+1;
            if(whole){lo=0;hi=b.size;}
            if(newer)new_h5r_buffer_mark(&b,lo,hi);else old_h5r_buffer_mark(&a,lo,hi);
        }
        if(newer)new_h5r_buffer_flush(&b,0,b.size);else old_h5r_buffer_flush(&a,0,a.size);
    }
    double ms=(now_ms()-t)/500.0;
    benchmark=0;free(a.dirty_pages);free(b.dirty_pages);return ms;
}
int main(void) {
    unsigned sizes[]={1,17,4095,4096,4097,4*4096,63*4096,64*4096,65*4096+1,
        4095*4096+17,4096*4096,4097*4096+1,6501*4096,6501*4096+17};
    for(unsigned i=0;i<sizeof sizes/sizeof *sizes;++i)for(int f=0;f<2;++f)cases(sizes[i],f);
    boundaries();
    assert(allocated==destroyed);
    h5r_device d={0};d.be=&be;
    fail_shadow=1;assert(!old_h5r_buffer_create(&d,0,1,0,0,0));assert(!new_h5r_buffer_create(&d,0,1,0,0,0));fail_shadow=0;
    fail_backend=1;assert(!old_h5r_buffer_create(&d,0,1,0,0,0));assert(!new_h5r_buffer_create(&d,0,1,0,0,0));fail_backend=0;
    printf("PASS %u state/ordered byte-trace comparisons, create/Lock/mark/flush/relock/Reset/destroy, allocation failures\n",checks);
    for(int whole=0;whole<2;++whole) {
        double old_ms=bench(0,whole),new_ms=bench(1,whole);
        printf("BENCH %s 6501 pages (partial last), 286 flushes/330 marks: old %.6f new %.6f ms/frame ratio %.2f\n",whole?"whole":"sparse",old_ms,new_ms,old_ms/(new_ms?new_ms:1));
    }
    return 0;
}
'''


class DirtyBitmapTest(unittest.TestCase):
    def test_differential_real_c_and_benchmark(self):
        old = (ROOT / 'tests/fixtures/h5r_buffer_byte_pages.c').read_text(encoding='utf8')
        self.assertEqual(hashlib.sha256(old.encode()).hexdigest(),
                         '2c5f08208fc714c51cf90a037f72703926d05655a596aec38e07c55ee454a0de')
        new = (ROOT / 'android/render/h5r_objects.c').read_text(encoding='utf8')
        device = (ROOT / 'android/render/h5r_device.c').read_text(encoding='utf8')
        compile_probe('h5r_dirty_bitmap', HARNESS, {
            'old.h': bodies(old, 'old_', False),
            'new.h': BUILTINS + bodies(new, 'new_', True),
            'reset.h': function(device, 'COM_METHOD(dev, Reset,'),
        }, extra_flags=('/O2', '/wd4505'))


if __name__ == '__main__':
    unittest.main()

