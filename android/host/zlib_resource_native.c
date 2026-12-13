/* Scope cooperative waiting to the original archive/resource preparation loop.
 * Its command pumping and busy predicate still execute in the original body. */
#include "host.h"
#include <errno.h>
#include <time.h>
#include <sched.h>
#include "native_mode.h"
#ifndef RESOURCE_EDITION
#define RESOURCE_EDITION 0
#endif
#ifndef HOMM5_LEGACY_UI
extern void sub_00B73DB0(void);
#define RESOURCE_ORIGINAL sub_00B73DB0
#define RESOURCE_POLL_RETURN 0x00B73E45u
#define RESOURCE_SLEEP_IAT 0x00E0A174u
extern void sub_00C68F50(void);
#define GEOMETRY_ORIGINAL sub_00C68F50
#define GEOMETRY_POLL_RETURN 0x00C68FB2u
extern void sub_00C67E00(void);
#define MATRIX_ORIGINAL sub_00C67E00
#define MATRIX_ENTRY 0x00C67E00u
extern void sub_00C68210(void);
#define SKIN_ORIGINAL sub_00C68210
#else
#if RESOURCE_EDITION == 1
extern void sub_009354B0(void);
#define RESOURCE_ORIGINAL sub_009354B0
#define RESOURCE_POLL_RETURN 0x00935545u
#define RESOURCE_SLEEP_IAT 0x00DE3190u
extern void sub_008C5FF0(void);
#define GEOMETRY_ORIGINAL sub_008C5FF0
#define GEOMETRY_POLL_RETURN 0x008C6052u
extern void sub_008C4EA0(void);
#define MATRIX_ORIGINAL sub_008C4EA0
#define MATRIX_ENTRY 0x008C4EA0u
extern void sub_008C52B0(void);
#define SKIN_ORIGINAL sub_008C52B0
#else
extern void sub_00480D40(void);
#define RESOURCE_ORIGINAL sub_00480D40
#define RESOURCE_POLL_RETURN 0x00480DD5u
#define RESOURCE_SLEEP_IAT 0x00DBA194u
extern void sub_00A468D0(void);
#define GEOMETRY_ORIGINAL sub_00A468D0
#define GEOMETRY_POLL_RETURN 0x00A46932u
extern void sub_00A45780(void);
#define MATRIX_ORIGINAL sub_00A45780
#define MATRIX_ENTRY 0x00A45780u
extern void sub_00A45B90(void);
#define SKIN_ORIGINAL sub_00A45B90
#endif
#endif
static _Thread_local unsigned resource_wait_depth;
static _Thread_local unsigned resource_wait_polls;
static void_fn resource_previous_sleep;

static void resource_sleep(void)
{
    if (!resource_wait_depth || (MEM32(g_esp) != RESOURCE_POLL_RETURN &&
        MEM32(g_esp) != GEOMETRY_POLL_RETURN) ||
        MEM32(g_esp + 4) != 0) { resource_previous_sleep(); return; }
    /* A producer may be doing native I/O/inflate with the machine released,
     * and not yet appear in machine_contended(). Always release here. A short
     * The loop pumps progress callbacks too: first yield for eight polls,
     * then wait 50 us for 24 polls, and only then wait 250 us. Saturate the
     * counter; nested scopes have independent backoff, restored on return.
     * No wait/guest callback occurs with the guest machine held. */
    void_blocking_begin();
    unsigned poll = resource_wait_polls;
    if (poll < 32) ++resource_wait_polls;
    if (poll < 8) sched_yield();
    else {
        struct timespec delay = {0, poll < 32 ? 50000L : 250000L};
        while (nanosleep(&delay, &delay) && errno == EINTR) {}
    }
    void_blocking_end();
    g_eax = 0;
    g_esp += 8u;
    static uint64_t releases;
    ++releases;
    if (void_verbose && (releases <= 4 || !(releases & (releases - 1))))
        void_log("[resource-wait] released polls %llu", (unsigned long long)releases);
}

static void resource_sleep_install(void)
{
    if (resource_previous_sleep) return;
    uint32_t module = void_module_handle("kernel32.dll");
    uint32_t name = module ? void_gstrdup("Sleep") : 0;
    uint32_t thunk = name ? void_module_proc(module, name) : 0;
    if (name) void_gfree(name);
    void_fn original = thunk ? void_dispatch_find(thunk) : NULL;
    if (original && original != resource_sleep) {
        resource_previous_sleep = original;
        void_dispatch_add(thunk, resource_sleep);
    }
}
/* Recompiled ICALLs normally push RECOMP_RETADDR, not the x86 return PC.
 * The build seam routes only the certified poll instruction through here.
 * Expose its real PC during Sleep, then restore the original dead stack word.
 * Resolve the live IAT so any existing import hook remains in the route. */
static void resource_poll_sleep(uint32_t return_pc)
{
    uint32_t frame = g_esp, saved = MEM32(frame);
    MEM32(frame) = return_pc;
    void_resolve(MEM32(RESOURCE_SLEEP_IAT))();
    MEM32(frame) = saved;
}
void void_resource_poll_sleep(void) { resource_poll_sleep(RESOURCE_POLL_RETURN); }
void void_resource_geometry_poll_sleep(void) { resource_poll_sleep(GEOMETRY_POLL_RETURN); }
static void resource_wait_call(void_fn original)
{
    resource_sleep_install();
    unsigned previous_polls = resource_wait_polls;
    resource_wait_polls = 0;
    ++resource_wait_depth;
    original();
    --resource_wait_depth;
    resource_wait_polls = previous_polls;
}
void void_resource_wait(void) { resource_wait_call(RESOURCE_ORIGINAL); }
void void_resource_geometry_wait(void) { resource_wait_call(GEOMETRY_ORIGINAL); }
void void_resource_geometry_wait_dispatch(void) { void_resource_geometry_wait(); }
void void_resource_wait_dispatch(void) { void_resource_wait(); }

static int resource_original(void)
{
    static void_native_mode_cache mode = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&mode, "native-resource-original", "[resource-native] original=%d");
}
/* This exact MMX kernel was already ported and differentially tested for all
 * editions, but native-skin-math is opt-in. Admit its measured one-bone entry
 * by default here; retain an explicit original-mode escape. */
void void_skin_math_one(void);
void void_resource_skin_one(void)
{
    if (resource_original()) SKIN_ORIGINAL();
    else void_skin_math_one();
}

typedef float resource_f4 __attribute__((vector_size(16)));
typedef uint32_t resource_u4 __attribute__((vector_size(16)));
static resource_f4 resource_nan(resource_f4 value, resource_f4 dest, resource_f4 source)
{
    resource_u4 r, d, s;
    memcpy(&r,&value,16);memcpy(&d,&dest,16);memcpy(&s,&source,16);
    resource_u4 rn=(r&0x7FFFFFFFu)>0x7F800000u;
    if (__builtin_reduce_or(rn)) {
        resource_u4 dn=(d&0x7FFFFFFFu)>0x7F800000u, sn=(s&0x7FFFFFFFu)>0x7F800000u;
        resource_u4 nan=(dn&(d|0x00400000u))|(~dn&sn&(s|0x00400000u))|(~(dn|sn)&0xFFC00000u);
        r=(rn&nan)|(~rn&r);memcpy(&value,&r,16);
    }
    return value;
}
static resource_f4 resource_add(resource_f4 a,resource_f4 b){return resource_nan(a+b,a,b);}
static resource_f4 resource_mul(resource_f4 a,resource_f4 b){return resource_nan(a*b,a,b);}
static resource_f4 resource_splat(uint32_t bits)
{
    resource_u4 b={bits,bits,bits,bits};resource_f4 r;memcpy(&r,&b,16);return r;
}
static uint32_t resource_lane(resource_f4 v,unsigned lane)
{
    uint32_t result;memcpy(&result,(const uint8_t*)&v+lane*4u,4);return result;
}
static int matrix_try(void)
{
    uint32_t e=g_esp, matrix=g_ecx, in=g_edx;
    if (e<64 || !void_vm_readable(e,12)) return 0;
    uint32_t out=MEM32(e+4), count=MEM32(e+8), pairs=count/2u;
    /* The odd prologue has an opaque helper. Keep it and any call crossing a
     * cooperative handoff in the original; no speculative input/cache reads. */
    if (count<2 || count>(1u<<20) || (count&1u) ||
        (recomp_yield_hook && ((uint64_t)g_backedges+pairs>=RECOMP_YIELD_EVERY)) ||
        !void_vm_readable(matrix,64) || !void_vm_readable(in,count*12u) ||
        !void_vm_writable(out,count*12u)) return 0;
    if (((uint64_t)matrix<e+12u && (uint64_t)matrix+64u>e-64u) ||
        ((uint64_t)in<e+12u && (uint64_t)in+count*12u>e-64u) ||
        ((uint64_t)out<e+12u && (uint64_t)out+count*12u>e-64u)) return 0;
    uint32_t _cf=g_flag_cf,_flag_k=g_flag_k,_flag_a=g_flag_a,_flag_b=g_flag_b;
    RECOMP_ENTER(MATRIX_ENTRY);
    (void)_cf;(void)_flag_k;(void)_flag_a;(void)_flag_b;
    resource_f4 m[4],c[4];memcpy(m,GPTR(matrix),64);
    for(unsigned col=0;col<4;++col)
        for(unsigned row=0;row<4;++row)memcpy((uint8_t*)&c[col]+row*4u,(uint8_t*)&m[row]+col*4u,4);
    resource_f4 first={0},second={0};
    for(uint32_t i=0;i<pairs;++i) {
        resource_f4 x0=resource_splat(MEM32(in)),x1=resource_splat(MEM32(in+12));
        first=resource_mul(x0,c[0]);second=resource_mul(x1,c[0]);
        resource_f4 y0=resource_splat(MEM32(in+4)),y1=resource_splat(MEM32(in+16));
        first=resource_add(first,resource_mul(y0,c[1]));
        second=resource_add(second,resource_mul(y1,c[1]));
        resource_f4 z0=resource_splat(MEM32(in+8)),z1=resource_splat(MEM32(in+20));
        first=resource_add(first,resource_mul(z0,c[2]));
        second=resource_add(second,resource_mul(z1,c[2]));
        first=resource_add(first,c[3]);second=resource_add(second,c[3]);
        for(unsigned lane=0;lane<3;++lane)MEM32(out+lane*4u)=resource_lane(first,lane);
        for(unsigned lane=0;lane<3;++lane)MEM32(out+12u+lane*4u)=resource_lane(second,lane);
        in+=24;out+=24;
    }
    resource_f4 regs[8]={resource_splat(resource_lane(first,1)),resource_splat(resource_lane(first,2)),
        resource_splat(resource_lane(second,1)),resource_splat(resource_lane(second,2)),c[0],c[1],c[2],c[3]};
    memcpy(g_xmm,regs,sizeof regs);
    MEM32(e+8)=pairs;
    g_eax=matrix;g_ecx=0;g_esp=e+12;
    g_backedges+=pairs;
    g_flag_k=FK_DEC;g_flag_a=g_flag_b=1;g_flag_cf=0;
    return 1;
}
void void_resource_matrix(void)
{
    if (resource_original() || !matrix_try()) MATRIX_ORIGINAL();
}
void void_resource_matrix_dispatch(void) { void_resource_matrix(); }
