#define _GNU_SOURCE
#define RECOMP_GENERATED_CODE 1
#define RECOMP_PLAIN_MEMORY 1
#define VOID_GUEST_BASE 0
#include <assert.h>
#include <signal.h>
#include <setjmp.h>
#include <inttypes.h>
#include <sys/mman.h>
#include "recomp_types.h"
#define lift32_env(p,s,l,r,...) (lift32_env)((uintptr_t)(p),(s),(l),(r),0x00401000u)
uint32_t g_eax,g_edx,g_ecx,g_esp,g_ebp,g_ebx,g_esi,g_edi;
#ifdef RECOMP_X87_WINDOW
double g_st_win[RECOMP_X87_SLOTS]; int64_t g_st_i64_win[RECOMP_X87_SLOTS]; int g_fp_sp=128;
#else
double g_st[8]; int64_t g_st_i64[8];
#endif
int g_fp_top,void_fpu_cmp;
uint16_t g_fpu_cw,g_fpu_sw,g_fpu_tw; unsigned g_fpu_top_bias;
uint32_t g_mxcsr;
uint64_t g_fp_round_mask,g_fp_store_mask;
uint64_t g_mm[8];
#include "math32_lowerings.inc"
#include "math32_local_status.inc"
#include "math32_review.inc"
static unsigned trapped; static uint32_t trap_pc;
void void_lift_trap(uint32_t pc,const char *reason) {
    assert(strstr(reason,"#DE") || strstr(reason,"environment")); trapped++; trap_pc=pc;
}
static uint64_t rng=UINT64_C(0x9e3779b97f4a7c15);
static uint64_t rnd(void) { rng^=rng<<13;rng^=rng>>7;return rng^=rng<<17; }
static double frombits(uint64_t u) { double v;memcpy(&v,&u,8);return v; }
static uint64_t bits(double v) { uint64_t u;memcpy(&u,&v,8);return u; }
static uint64_t ref_fist(double v,unsigned width,uint16_t cw,int chop) {
    uint64_t r=0;
    __asm__ volatile("fninit; fldcw %0; fldl %1"::"m"(cw),"m"(v):"st");
    if(width==16) { uint16_t q;
        if(chop)__asm__ volatile("fisttps %0":"=m"(q)::"st");
        else __asm__ volatile("fistps %0":"=m"(q)::"st"); r=q;
    } else if(width==32) { uint32_t q;
        if(chop)__asm__ volatile("fisttpl %0":"=m"(q)::"st");
        else __asm__ volatile("fistpl %0":"=m"(q)::"st"); r=q;
    } else {
        if(chop)__asm__ volatile("fisttpll %0":"=m"(r)::"st");
        else __asm__ volatile("fistpll %0":"=m"(r)::"st");
    }
    __asm__ volatile("fninit":::"st");return r;
}
static double ref_scale(double x,double y) {
    double r;__asm__ volatile("fninit; fldl %2; fldl %1; fscale; fstpl %0; fninit":"=m"(r):"m"(x),"m"(y):"st","st(1)");return r;
}
static void ref_env_top(uint8_t *env,uint8_t *out,uint8_t *image,unsigned small,const double *v) {
    uint8_t original[108];
    __asm__ volatile("fninit; fldl 56(%1); fldl 48(%1); fldl 40(%1); fldl 32(%1); fldl 24(%1); fldl 16(%1); fldl 8(%1); fldl (%1); fnsave (%0)"::"r"(original),"r"(v):"memory","st","st(1)","st(2)","st(3)","st(4)","st(5)","st(6)","st(7)");
    if(small)__asm__ volatile("frstor (%0); data16 fldenv (%1); data16 fnstenv (%2); fnsave (%3); fninit"::"r"(original),"r"(env),"r"(out),"r"(image):"memory","st","st(1)","st(2)","st(3)","st(4)","st(5)","st(6)","st(7)");
    else __asm__ volatile("frstor (%0); fldenv (%1); fnstenv (%2); fnsave (%3); fninit"::"r"(original),"r"(env),"r"(out),"r"(image):"memory","st","st(1)","st(2)","st(3)","st(4)","st(5)","st(6)","st(7)");
}
static void review_fix1(void) {
    int64_t exact=INT64_C(9007199254740993),native;
    uint8_t env[28],image[108];
    for(unsigned op=0;op<3;op++) {
        if(op==0)__asm__ volatile("fninit; fildll %1; fnstenv (%2); fninit; fldenv (%2); fistpll %0; fninit":"=m"(native):"m"(exact),"r"(env):"memory","st");
        if(op==1)__asm__ volatile("fninit; fildll %1; fnstenv (%2); fnsave (%3); fldenv (%2); fistpll %0; fninit":"=m"(native):"m"(exact),"r"(env),"r"(image):"memory","st");
        if(op==2)__asm__ volatile("fninit; fildll %1; fnstenv (%2); fstp %%st(0); fldenv (%2); fistpll %0; fninit":"=m"(native):"m"(exact),"r"(env):"memory","st");
        lift32_fninit();fp_push_i64(exact);lift32_env(env,0,0,0);
        if(op==0)lift32_fninit();
        if(op==1)lift32_env(image,0,0,1);
        if(op==2)(void)fp_pop();
        lift32_env(env,0,1,0);
        assert(lift32_fist_st0(g_st[0],g_st_i64[0],64,g_fpu_cw,0)==(uint64_t)native && native==exact);
    }
    for(unsigned op=0;op<3;op++) {
        lift32_fninit();fp_push_i64(exact);
        if(op==0){emitted_review_fchs();emitted_review_fchs();}
        if(op==1)emitted_review_fabs();
        if(op==2)emitted_review_duplicate();
        assert(lift32_fist_st0(g_st[0],g_st_i64[0],64,g_fpu_cw,0)==(uint64_t)exact);
    }
    lift32_fninit();fp_push_i64(INT64_MIN);emitted_review_fchs();emitted_review_fchs();
    assert(lift32_fist_st0(g_st[0],g_st_i64[0],64,g_fpu_cw,0)==(uint64_t)INT64_MIN);
    g_eax=0x40000000;g_ecx=2;g_edx=g_ebx=0;emitted_review_flags();assert(g_edx==1 && g_ebx==1);
    review_addr_memory[0x1000]=2;review_addr_memory[0x11000]=7;
    g_ebx=0x8000;g_esi=0x9000;g_eax=14;g_edx=0;emitted_review_addr16();assert(g_eax==7 && g_edx==0);
    lift32_fninit();fp_push(2);fp_push_i64(exact);emitted_review_guard(0);
    assert(g_st_i64[0]==exact && g_st[0]==(double)exact);
    emitted_review_guard(1);assert(g_st_i64[0]==0 && g_st[0]==(double)exact+2);
    /* Real guard pages: validate all image bytes before either state or memory changes. */
    uint8_t *page=mmap(0,8192,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_32BIT,-1,0);
    assert(page!=MAP_FAILED);memset(page,0xa5,8192);assert(mprotect(page+4096,4096,PROT_NONE)==0);
    review_span_begin=(uintptr_t)page;review_span_end=(uintptr_t)page+4096;
    for(unsigned small=0;small<2;small++)for(unsigned regs=0;regs<2;regs++)for(unsigned load=0;load<2;load++) {
        unsigned size=(small?14:28)+(regs?80:0);uint8_t *p=page+4096-size+1;
        lift32_fninit();fp_push_i64(exact);unsigned old=trapped;
        (lift32_env)((uintptr_t)p,small,load,regs,0xdeadbeef);
        assert(trapped==old+1 && trap_pc==0xdeadbeef && *p==0xa5 && g_st_i64[0]==exact && g_fp_top==1);
    }
    unsigned before_short=trapped;
    (lift32_env)((uintptr_t)(page+4096-60),0,0,1,0xdeadbeef);
    assert(trapped==before_short+1 && trap_pc==0xdeadbeef && g_st_i64[0]==exact && g_fp_top==1);
    for(unsigned i=4096-60;i<4096;i++)assert(page[i]==0xa5);
    review_span_end=0;
    g_edi=(uint32_t)(uintptr_t)(page+1);lift32_write(ADDR(g_edi),2,4);g_eax=14;g_edx=0;g_ecx=7;
    emitted_review_odd_div();emitted_review_odd_imul();assert(g_eax==7 && g_ecx==14);
    lift32_fninit();fp_push(1.5);emitted_fist_4();assert(lift32_read(ADDR(g_edi),8)==2);
    assert(lift32_status()==0x0220);
    /* MMX low unpack consumes exactly m32, including at a guard boundary. */
    g_edi=(uint32_t)(uintptr_t)(page+4092);lift32_write(ADDR(g_edi),2,4);g_mm[0]=0;
    uint64_t unpacked;
    __asm__ volatile("pxor %%mm0,%%mm0; punpcklwd (%1),%%mm0; movq %%mm0,%0; emms":"=m"(unpacked):"r"(page+4092):"memory","mm0");
    emitted_mmx_mem_1();assert(g_mm[0]==unpacked);
    assert(munmap(page,8192)==0);
    /* Conversion condition/status flags and ES/B are compared to native x87. */
    double values[]={1.5,-1.5,2.5,-2.5,1.0,1e200,NAN,INFINITY,0x1p-1074};
    for(unsigned rc=0;rc<4;rc++)for(unsigned j=0;j<sizeof values/sizeof *values;j++) {
        uint16_t cw=0x037f|(rc<<10),sw,before;int64_t q;double v=values[j];
        __asm__ volatile("fninit; fldcw %3; fldl %4; fnstsw %2; fistpll %0; fnstsw %1; fninit":"=m"(q),"=m"(sw),"=m"(before):"m"(cw),"m"(v):"memory","st");
        lift32_fninit();g_fpu_cw=cw;fp_push(v);g_fpu_sw=before&0xff;
        assert(lift32_fist_status(v,0,64,cw,0)==(uint64_t)q);(void)fp_pop();
        if(lift32_status()!=sw)fprintf(stderr,"status rc=%u value=%a actual=%04x expected=%04x\n",rc,v,lift32_status(),sw);
        assert(lift32_status()==sw);
    }
    memset(image,0,sizeof image);uint16_t cw=0x037e,sw=1,tw=0xffff,native_sw;
    memcpy(image,&cw,2);memcpy(image+4,&sw,2);memcpy(image+8,&tw,2);
    __asm__ volatile("fninit; frstor (%1); fnstsw %0; fninit":"=m"(native_sw):"r"(image):"memory","st");
    lift32_env(image,0,1,1);assert(lift32_status()==native_sw && native_sw==0x8081);
    lift32_env(env,0,0,0);assert(lift32_status()==1);lift32_fnclex();assert(lift32_status()==0);
    lift32_fninit();fp_push(37);g_fpu_tw=0xffff;
    assert(lift32_fist_status(g_st[0],0,32,g_fpu_cw,0)==0x80000000u && (lift32_status()&0x41)==0x41);
    puts("PASS review_fix1 physical=3 shadow=4 flags=2 guard=2 spans=9 alignment=3 addr16=1 mmx_boundary=1 status=40");
}
static void review_fix2(void) {
    void (*stores[])(void)={emitted_r2_fstp_0,emitted_r2_fstp_1,emitted_r2_fstp_2,emitted_r2_fstp_3,emitted_r2_fstp_4,emitted_r2_fstp_5,emitted_r2_fstp_6,emitted_r2_fstp_7};
    void (*refs[])(uint8_t*,int64_t*,uint16_t*)={native_r2_fstp_0,native_r2_fstp_1,native_r2_fstp_2,native_r2_fstp_3,native_r2_fstp_4,native_r2_fstp_5,native_r2_fstp_6,native_r2_fstp_7};
    for(unsigned i=0;i<8;i++) {
        uint8_t expected[28],actual[28];int64_t native;uint16_t sw,tw;
        refs[i](expected,&native,&sw);
        lift32_fninit();fp_push(1);stores[i]();lift32_env(actual,0,0,0);
        assert(g_fp_top==(i==0?0:1));
        memcpy(&tw,expected+8,2);assert(lift32_tags()==tw);
        assert(!memcmp(expected+8,actual+8,2));
        assert(lift32_fist_status(g_st[0],g_st_i64[0],64,g_fpu_cw,0)==(uint64_t)native);
        (void)fp_pop();assert(lift32_status()==sw && g_fp_top==(i<2?0:1));
    }
    int64_t exact=INT64_C(9007199254740993),q;uint8_t env[28];
    __asm__ volatile("fninit; fld1; fildll %1; fnstenv (%2); faddp; fldenv (%2); fistpll %0; fninit":"=m"(q):"m"(exact),"r"(env):"memory","st");
    lift32_fninit();fp_push(1);fp_push_i64(exact);lift32_env(env,0,0,0);
    emitted_r2_pop();lift32_env(env,0,1,0);
    assert(lift32_fist_status(g_st[0],g_st_i64[0],64,g_fpu_cw,0)==(uint64_t)q && q==exact);
    lift32_fninit();fp_push_i64(exact);emitted_r2_fstp_1();
    assert(lift32_fist_status(g_st[0],g_st_i64[0],64,g_fpu_cw,0)==(uint64_t)exact);
    g_eax=0x40000000;g_ecx=2;g_edx=0;_flag_a=_flag_b=0;emitted_r2_sbb();assert(g_edx==0xffffffffu);
    double v=1.5;uint32_t r;uint16_t sw;
    __asm__ volatile("fninit; fldl %2; fistpl %0; fld1; fnstsw %1; fninit":"=m"(r),"=m"(sw):"m"(v):"memory","st");
    lift32_fninit();fp_push(v);(void)lift32_fist_status(v,0,32,g_fpu_cw,0);(void)fp_pop();fp_push(1);
    assert(lift32_status()==sw && sw==0x3820);
    for(unsigned i=0;i<4;i++) {
        double x=i<2?copysign(0.0,i?-1:1):copysign(INFINITY,i==3?-1:1),y=i<2?INFINITY:-INFINITY,result=lift32_fscale(x,y),native;
        __asm__ volatile("fninit; fldl %2; fldl %1; fscale; fstpl %0; fninit":"=m"(native):"m"(x),"m"(y):"memory","st","st(1)");
        assert(isnan(result)&&isnan(native)&&signbit(result)==signbit(native));
        lift32_fninit();fp_push(result);emitted_r2_fxam();assert(lift32_status()&0x200);
        uint16_t scale_sw;
        __asm__ volatile("fninit; fldl %2; fldl %1; fscale; fxam; fnstsw %0; fninit":"=m"(scale_sw):"m"(x),"m"(y):"memory","st","st(1)");
        lift32_fninit();fp_push(y);fp_push(x);g_st[0]=lift32_fscale(g_st[0],g_st[1]);emitted_r2_fxam();assert(lift32_status()==scale_sw);
    }
    uint8_t *page=mmap(0,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_32BIT,-1,0);assert(page!=MAP_FAILED);
    g_edi=(uint32_t)(uintptr_t)(page+1);lift32_write(ADDR(g_edi),0x80007fff1234ffffull,8);
    for(unsigned i=0;i<4;i++) {
        void (*ops[])(void)={emitted_mmx_mem_0,emitted_mmx_mem_1,emitted_mmx_mem_2,emitted_mmx_mem_3};g_mm[0]=0x1000200030004ull;ops[i]();
    }
    emitted_r2_sw();assert(lift32_read(ADDR(g_edi),2)==lift32_status());assert(munmap(page,4096)==0);
    puts("PASS review_fix2 FSTP_tags=8 exact_copy=1 pop_shadow=1 SBB=1 push_C1=1 invalid_scale_sign=4 odd_MMX=4 odd_SW=1");
}
static void review_fix3(void) {
    void (*ops[])(void)={emitted_r3_0,emitted_r3_1,emitted_r3_2,emitted_r3_3,emitted_r3_4,emitted_r3_5};
    void (*refs[])(double,int64_t,int64_t,uint16_t,unsigned,uint8_t*,int64_t*)={native_r3_0,native_r3_1,native_r3_2,native_r3_3,native_r3_4,native_r3_5};
    int64_t n=INT64_C(9007199254740993);unsigned cases=0;
    for(unsigned op=0;op<6;op++) {
        uint8_t expected[28],before[28];int64_t q;
        refs[op](1,n,0,0x037f,0,expected,&q);
        lift32_fninit();fp_push_i64(n);fp_push(1);ops[op]();
        assert(q==n && g_st_i64[0]==n);
        assert(lift32_fist_status(g_st[0],g_st_i64[0],64,g_fpu_cw,0)==(uint64_t)q);cases++;
        /* Restore the popped physical slot: its result, never stale FILD data. */
        int64_t source=op>=4?n:3;
        refs[op](0,1,source,0x037f,1,expected,&q);
        lift32_fninit();fp_push_i64(1);fp_push_i64(source);lift32_env(before,0,0,0);ops[op]();lift32_env(before,0,1,0);
        assert(g_st_i64[0]==0);
        assert(lift32_fist_status(g_st[0],g_st_i64[0],64,g_fpu_cw,0)==(uint64_t)q);cases++;
    }
    int64_t exacts[]={INT64_C(9007199254740993),INT64_MAX,-INT64_MAX};
    for(unsigned op=0;op<6;op++)for(unsigned pc=0;pc<4;pc++)for(unsigned rc=0;rc<4;rc++)for(unsigned i=0;i<3;i++) {
        uint16_t cw=0x007f|(pc<<8)|(rc<<10),sw,tw;uint8_t expected[28];int64_t q;
        refs[op](0,n,exacts[i],cw,0,expected,&q);
        lift32_fninit();g_fpu_cw=cw;fp_push_i64(n);fp_push_i64(exacts[i]);ops[op]();
        memcpy(&sw,expected+4,2);memcpy(&tw,expected+8,2);
        assert(lift32_status()==sw && lift32_tags()==tw && g_st_i64[0]==n);
        assert(lift32_fist_status(g_st[0],g_st_i64[0],64,g_fpu_cw,0)==(uint64_t)q);cases++;
    }
    double values[]={0.,-0.,1.,-1.,1.1,-1.1,0x1.fffffffffffffp0,0x1.0000000000001p0,INFINITY,-INFINITY,NAN};
    for(unsigned op=0;op<6;op++)for(unsigned pc=0;pc<4;pc++)for(unsigned rc=0;rc<4;rc++)for(unsigned i=0;i<sizeof(values)/sizeof(*values);i++)for(unsigned restore=0;restore<2;restore++) {
        uint16_t cw=0x007f|(pc<<8)|(rc<<10),sw,tw;uint8_t expected[28],before[28];int64_t q;
        refs[op](values[i],i&1?0:1,0,cw,restore,expected,&q);
        lift32_fninit();g_fpu_cw=cw;fp_push_i64(i&1?0:1);fp_push(values[i]);lift32_env(before,0,0,0);ops[op]();
        memcpy(&sw,expected+4,2);memcpy(&tw,expected+8,2);
        if(lift32_status()!=sw || lift32_tags()!=tw) { fprintf(stderr,"selfpop op=%u pc=%u rc=%u value=%a sw=%04x/%04x tw=%04x/%04x\n",op,pc,rc,values[i],lift32_status(),sw,lift32_tags(),tw);abort(); }
        if(restore)lift32_env(before,0,1,0);
        uint64_t actual=lift32_fist_status(g_st[0],g_st_i64[0],64,g_fpu_cw,0);
        if(actual!=(uint64_t)q) {fprintf(stderr,"selfpop restored=%u op=%u pc=%u rc=%u value=%a q=%" PRIx64 "/%" PRIx64 "\n",restore,op,pc,rc,values[i],actual,(uint64_t)q);abort();}cases++;
    }
    printf("PASS review_fix3 selfpop=%u six_ops exact_survivor restored_payload SW_TW all_PC_RC\n",cases);
}

int main(void) {
    review_fix3();
    review_fix2();
    review_fix1();trapped=0;
    emitted_local_status_probe();
    unsigned conversions=0,scales=0,faults=0,images=0,mmx=0,fresh=0;
    double edge[]={0.0,-0.0,0.5,-0.5,1.5,-1.5,2.5,-2.5,32767,32768,-32768,-32769,
        2147483647.,2147483648.,-2147483648.,-2147483649.,0x1p63,-0x1p63,
        INFINITY,-INFINITY,NAN,0x1p-1074,-0x1p-1074,0x1p-1022,-0x1p-1022,
        32767.5,-32768.5,2147483647.5,-2147483648.5,0x1.fffffffffffffp62,-0x1.0000000000001p63,
        0x1.fffffffffffffp1023,-0x1.fffffffffffffp1023,
        frombits(UINT64_C(0x7ff8000000001234)),frombits(UINT64_C(0xfff8000000001234)),
        frombits(UINT64_C(0x7ff0000000000001)),frombits(UINT64_C(0xfff0000000000001))};
    unsigned edge_count=sizeof edge/sizeof *edge;
    for(unsigned w=16;w<=64;w*=2)for(unsigned rc=0;rc<4;rc++)for(int chop=0;chop<2;chop++) {
        uint16_t cw=0x037f|(rc<<10);
        for(unsigned j=0;j<10000+edge_count;j++) {
            double v=j<edge_count?edge[j]:frombits(rnd());
            uint64_t mask=UINT64_MAX>>(64-w),a=lift32_fist(v,w,cw,chop)&mask,b=ref_fist(v,w,cw,chop);
            if(a!=b) { fprintf(stderr,"FIST %u rc%u chop%d %a: %016" PRIx64 " != %016" PRIx64 "\n",w,rc,chop,v,a,b);return 1; }
            conversions++;
        }
    }
    double exps[]={0,-0.,1,-1,0.5,-0.5,1024,-1075,0x1p31,-0x1p31,0x1p63,-0x1p63,INFINITY,-INFINITY,NAN,0x1p-1074};
    for(unsigned i=0;i<edge_count;i++)for(unsigned j=0;j<16;j++) {
        double a=lift32_fscale(edge[i],exps[j]),b=ref_scale(edge[i],exps[j]);
        if(!(isnan(a)&&isnan(b)) && bits(a)!=bits(b)) {fprintf(stderr,"FSCALE %a %a: %a != %a\n",edge[i],exps[j],a,b);return 1;} scales++;
    }
    for(unsigned i=0;i<20000;i++) {
        double x=frombits(rnd()),y=frombits(rnd()),a=lift32_fscale(x,y),b=ref_scale(x,y);
        if(!(isnan(a)&&isnan(b)) && bits(a)!=bits(b)) {fprintf(stderr,"FSCALE random %a %a: %a != %a\n",x,y,a,b);return 1;} scales++;
    }
    uint8_t *guest=mmap(0,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_32BIT,-1,0);
    assert(guest!=MAP_FAILED && (uintptr_t)guest<=UINT32_MAX);g_edi=(uint32_t)(uintptr_t)guest;
    void (*fists[])(void)={emitted_fist_0,emitted_fist_1,emitted_fist_2,emitted_fist_3,emitted_fist_4,emitted_fist_5,emitted_fist_6,emitted_fist_7};
    unsigned widths[]={16,32,16,32,64,16,32,64};
    for(unsigned form=0;form<8;form++)for(unsigned rc=0;rc<4;rc++)for(unsigned j=0;j<512;j++) {
        double v=j<edge_count?edge[j]:frombits(rnd());uint16_t cw=0x037f|(rc<<10);
        lift32_fninit();g_fpu_cw=cw;fp_push(v);memset(guest,0xa5,16);fists[form]();
        uint64_t out=0;memcpy(&out,guest,widths[form]/8);
        assert(out==ref_fist(v,widths[form],cw,form>=5));
        assert(g_fp_top==(form<2?1:0) && guest[widths[form]/8]==0xa5 && g_fpu_cw==cw);fresh++;
    }
    lift32_fninit();for(unsigned i=0;i<8;i++){g_st[i]=11+i;g_st_i64[i]=11+i;}g_fp_top=8;g_fpu_tw=0;
    emitted_shadow_pop();assert(g_fp_top==7 && g_st[6]==29 && g_st_i64[6]==0);
    for(unsigned i=0;i<6;i++)assert(g_st_i64[i]==12+i);
    lift32_fninit();fp_push(1);fp_push_i64(INT64_C(9007199254740993));
    emitted_shadow_stale();assert(g_st_i64[0]==0);
    assert(lift32_fist_st0(g_st[0],g_st_i64[0],64,g_fpu_cw,0)==UINT64_C(9007199254740992));
    for(unsigned w=1;w<=4;w*=2)for(unsigned sign=0;sign<2;sign++)for(unsigned kind=0;kind<3;kind++) {
        uint32_t a=0,d=0,divisor=0,old_a,old_d;
        if(kind==1){a=0xffffffff;d=0xffffffff;divisor=1;}
        if(kind==2){if(w==1)a=0x8000;else d=1u<<(w*8-1); divisor=sign?0xffffffff:1;}
        old_a=a;old_d=d;trapped=0;
        lift32_divide(&a,&d,divisor,w,sign,0x12345678);
        if(kind!=1 || !sign) {assert(trapped==1 && trap_pc==0x12345678 && a==old_a && d==old_d);faults++;}
    }
    for(unsigned w=1;w<=4;w*=2) {
        uint32_t mask=w==4?UINT32_MAX:(1u<<(w*8))-1;
        uint32_t a=1u<<(w*8-1),d=mask;
        if(w==1)a|=0xff00;
        uint32_t before=a;trapped=0;
        lift32_divide(&a,&d,mask,w,1,0x12345678);
        assert(trapped==1&&a==before&&d==mask);faults++;
    }
    for(unsigned small=0;small<2;small++) {
        uint8_t expected[108],actual[108];unsigned size=small?94:108,env=small?14:28;
        double v[]={1.25,-0.,INFINITY,-42.};uint16_t cw=0x0b7f;
        __asm__ volatile("fninit; fldcw %0; fldl %1; fldl %2; fldl %3; fldl %4"::"m"(cw),"m"(v[3]),"m"(v[2]),"m"(v[1]),"m"(v[0]):"st","st(1)","st(2)","st(3)");
        if(small)__asm__ volatile("data16 fnsave (%0)"::"r"(expected):"memory");
        else __asm__ volatile("fnsave (%0)"::"r"(expected):"memory");
        lift32_fninit();g_fpu_cw=cw;for(int j=3;j>=0;j--)fp_push(v[j]);
        g_mxcsr=0x3f80;memset(actual,0xcc,sizeof actual);lift32_env(actual,small,0,1);
        /* IP/DP/FOP are historical and outside this lifter's state model. */
        unsigned step=small?2:4;
        assert(!memcmp(actual,expected,2)&&!memcmp(actual+step,expected+step,2)&&!memcmp(actual+2*step,expected+2*step,2));
        assert(!memcmp(actual+env,expected+env,40));assert(g_fpu_cw==0x37f&&g_fp_top==0&&g_fpu_tw==0xffff&&g_mxcsr==0x3f80);
        lift32_env(expected,small,1,1);assert(g_fpu_cw==cw&&g_fp_top==4&&lift32_top()==4);
        for(int j=0;j<4;j++)assert(bits(g_st[j])==bits(v[j]));
        expected[step]|=0x21;lift32_env(expected,small,1,0);assert((lift32_status()&0x21)==0x21);
        memset(actual,0xcc,sizeof actual);lift32_env(actual,small,0,0);assert((g_fpu_cw&63)==63);assert(actual[env]==0xcc);images+=4;
        for(unsigned top=0;top<8;top++)for(unsigned rc=0;rc<4;rc++) {
            uint16_t cw2=0x037f|(rc<<10),sw2=(top<<11)|0x4521,tw2=0x4924;
            memset(expected,0,sizeof expected);
            memcpy(expected,&cw2,2);memcpy(expected+step,&sw2,2);memcpy(expected+2*step,&tw2,2);
            lift32_env(expected,small,1,0);
            assert(lift32_status()==sw2 && g_fpu_tw==tw2 && lift32_top()==top && g_fpu_cw==cw2);
            lift32_env(actual,small,0,0);assert(lift32_top()==top && (g_fpu_cw&63)==63);images++;
        }
        lift32_fninit();int64_t exact=INT64_C(9007199254740993);fp_push_i64(exact);
        assert(lift32_fist_st0(g_st[0],g_st_i64[0],64,g_fpu_cw,0)==(uint64_t)exact);
        lift32_env(actual,small,0,1);lift32_env(actual,small,1,1);
        assert(lift32_fist_st0(g_st[0],g_st_i64[0],64,g_fpu_cw,1)==(uint64_t)exact);images++;
    }
    for(unsigned small=0;small<2;small++)for(unsigned top=0;top<8;top++)for(unsigned rc=0;rc<4;rc++) {
        uint8_t env[28]={0},native_env[28]={0},native_image[108],actual[28]={0};
        unsigned step=small?2:4;uint16_t cw=0x037f|(rc<<10),sw=(top<<11)|0x4521,tw=0x4924;
        double v[]={1,0.,-0.,INFINITY,-INFINITY,NAN,0x1p-1074,-42};
        int64_t shadows[]={1,0,0,0,0,0,0,-42};
        memcpy(env,&cw,2);memcpy(env+step,&sw,2);memcpy(env+2*step,&tw,2);
        ref_env_top(env,native_env,native_image,small,v);
        lift32_fninit();for(int i=7;i>=0;i--)fp_push(v[i]);memcpy(g_st_i64,shadows,sizeof shadows);
        lift32_env(env,small,1,0);lift32_env(actual,small,0,0);
        for(unsigned field=0;field<3;field++)assert(!memcmp(actual+field*step,native_env+field*step,2));
        for(unsigned i=0;i<8;i++) {
            double native_value=fp_ld80(native_image+28+10*i);
            assert((isnan(g_st[i])&&isnan(native_value)) || bits(g_st[i])==bits(native_value));
            assert(g_st_i64[i]==shadows[(i+top)&7]);
        }
        images++;
    }
    for(unsigned i=0;i<10000;i++) {
        uint64_t a=rnd(),b=i&1?rnd():a,r;
        uint64_t packed_edge[]={0,UINT64_MAX,UINT64_C(0x8000800080008000),UINT64_C(0x7fff7fff7fff7fff),
            UINT64_C(0xffff8000ffff7fff),UINT64_C(0x0000800000007fff),1,UINT64_C(0x800000007fffffff)};
        if(i<8){a=packed_edge[i];b=packed_edge[(i+1)&7];}
        memcpy(guest,&b,8);
#define MMX_REF(op) __asm__ volatile("movq %1,%%mm0; movq %2,%%mm1; " op " %%mm1,%%mm0; movq %%mm0,%0; emms":"=m"(r):"m"(a),"m"(b):"mm0","mm1","memory")
        g_mm[0]=a;g_mm[1]=b;emitted_mmx_0();MMX_REF("pmaxsw");assert(g_mm[0]==r);mmx++;
        g_mm[0]=a;emitted_mmx_mem_0();assert(g_mm[0]==r);mmx++;
        g_mm[0]=a;emitted_mmx_1();MMX_REF("punpcklwd");assert(g_mm[0]==r);mmx++;
        g_mm[0]=a;emitted_mmx_mem_1();assert(g_mm[0]==r);mmx++;
        g_mm[0]=a;emitted_mmx_2();MMX_REF("punpckhwd");assert(g_mm[0]==r);mmx++;
        g_mm[0]=a;emitted_mmx_mem_2();assert(g_mm[0]==r);mmx++;
        g_mm[0]=a;emitted_mmx_3();MMX_REF("packssdw");assert(g_mm[0]==r);mmx++;
        g_mm[0]=a;emitted_mmx_mem_3();assert(g_mm[0]==r);mmx++;
    }
    printf("PASS FIST=%u fresh_FIST=%u FSCALE=%u #DE=%u environment=%u MMX=%u shadow=2 local_status=72 local_tags=72\n",conversions,fresh,scales,faults,images,mmx);
    return 0;
}
