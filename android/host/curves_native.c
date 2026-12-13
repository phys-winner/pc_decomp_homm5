/* Packed particle-key curves. Preserve the archive's packed layout and x87
 * precision/rounding helpers while expressing search/interpolation directly. */
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#include "host.h"
#include <stdio.h>
#include "native_mode.h"

extern void sub_00BF5F30(void);
extern void sub_00BF60E0(void);

static inline uint32_t curve_status(uint32_t eax,int compare)
{
    uint32_t status=compare>=0x10000?(uint32_t)compare&0x4700u:
        compare==2?0x4500u:compare<0?0x0100u:compare==0?0x4000u:0;
    return (eax&0xFFFF0000u)|status;
}

void void_curve_native_word(void)
{
    uint32_t _cf=0,_flag_k=FK_NONE,_flag_a=0,_flag_b=0;
    RECOMP_REGS_LOCALS
    RECOMP_ENTER(0x00BF5F30u);
    (void)_cf;(void)_flag_k;(void)_flag_a;(void)_flag_b;
    X87_CHECK_ENTER();
    PUSH32(esp,ecx);
    eax=(eax&0xFFFF0000u)|MEM16(ecx);
    if((uint16_t)eax==1) {
        eax=MEM32(ecx+2);
        ecx=(ecx&0xFFFF0000u)|MEM16(eax+2);
        edx=MEM32(esp+0xC);
        MEM16(edx)=(uint16_t)ecx;
        ecx=POP32_VAL(esp);
    } else {
        /* fld before the esi push: [esp+8] is still the caller's time. */
        fp_push(*(float*)&MEM32(esp+8));
        PUSH32(esp,esi);
        g_st_i64[0]=0;
        _st[0]-=(double)MEMF(0x00E0AB70u);
        _st[0]=fp_pc(_st[0]);
        double time=_st[0];
        (void)time;
        esi=(uint32_t)(int32_t)(int16_t)eax;
        PUSH32(esp,edi);
        edi=0;
        { float _v=fp_f32(fp_pop()); *(float*)ADDR(esp+0x10)=_v; }
        --esi;
        fp_push(*(float*)&MEM32(esp+0x10)); /* curve-fist-word */
        { uint64_t _q=lift32_fist_status(_st[0],g_st_i64[0],32,_fpu_cw,0);
          lift32_write(ADDR(esp+8),_q,4); (void)fp_pop(); }
        if((int32_t)esi>1) {
            PUSH32(esp,ebx);
            ebx=MEM32(ecx+2);
            PUSH32(esp,ebp);
            ebp=MEM32(esp+0x10);
            int more;
            do {
                eax=esi+edi;
                edx=(int32_t)eax<0?UINT32_MAX:0;
                eax=(uint32_t)((int32_t)(eax-edx)>>1);
                if((int16_t)MEM16(ebx+eax*4u)>(int16_t)ebp)esi=eax;
                else edi=eax;
                eax=esi-edi;
                more=(int32_t)eax>1;
                RECOMP_BACKEDGE();
            } while(more);
            ebp=POP32_VAL(esp);
            ebx=POP32_VAL(esp);
        }
        ecx=MEM32(ecx+2);
        edx=(edx&0xFFFF0000u)|MEM16(ecx+edi*4u+2);
        eax=MEM32(esp+0x14);
        edi=POP32_VAL(esp);
        MEM16(eax)=(uint16_t)edx;
        esi=POP32_VAL(esp);
        ecx=POP32_VAL(esp);
    }
    X87_CHECK_EXIT(0x00BF5F30u,0,0,0);
    esp+=12;
    RECOMP_EXIT_P(0xFFu);
}

void void_curve_native_scalar(void)
{
    uint32_t _cf=0,_flag_k=FK_NONE,_flag_a=0,_flag_b=0;
    RECOMP_REGS_LOCALS
    RECOMP_ENTER(0x00BF60E0u);
    (void)_cf;(void)_flag_k;(void)_flag_a;(void)_flag_b;
    X87_CHECK_ENTER();
    eax=(eax&0xFFFF0000u)|MEM16(ecx);
    esp-=8;
    if((uint16_t)eax==1) {
        eax=MEM32(ecx+2);
        ecx=MEM32(eax+2);
        edx=MEM32(esp+0x10);
        MEM32(edx)=ecx;
        esp+=8;
    } else {
        fp_push(*(float*)&MEM32(esp+0xC));
        PUSH32(esp,esi);
        g_st_i64[0]=0;
        _st[0]-=(double)MEMF(0x00E0AB70u);
        _st[0]=fp_pc(_st[0]);
        double time=_st[0];
        (void)time;
        esi=(uint32_t)(int32_t)(int16_t)eax;
        PUSH32(esp,edi);
        edi=0;
        { float _v=fp_f32(fp_pop()); *(float*)ADDR(esp+8)=_v; }
        --esi;
        fp_push(*(float*)&MEM32(esp+8)); /* curve-fist-scalar */
        { uint64_t _q=lift32_fist_status(_st[0],g_st_i64[0],32,_fpu_cw,0);
          lift32_write(ADDR(esp+0xC),_q,4); (void)fp_pop(); }
        if((int32_t)esi>1) {
            PUSH32(esp,ebx);
            ebx=MEM32(ecx+2);
            PUSH32(esp,ebp);
            ebp=MEM32(esp+0x14);
            int more;
            do {
                eax=esi+edi;
                edx=(int32_t)eax<0?UINT32_MAX:0;
                eax=(uint32_t)((int32_t)(eax-edx)>>1);
                edx=eax*3u;
                if((int16_t)MEM16(ebx+edx*2u)>(int16_t)ebp)esi=eax;
                else edi=eax;
                eax=esi-edi;
                more=(int32_t)eax>1;
                RECOMP_BACKEDGE();
            } while(more);
            ebp=POP32_VAL(esp);
            ebx=POP32_VAL(esp);
        }
        eax=MEM32(ecx+2);
        edx=esi*3u;
        esi=(uint32_t)(int32_t)(int16_t)MEM16(eax+edx*2u);
        ecx=eax+edi*6u;
        edx=eax+edx*2u;
        eax=(uint32_t)(int32_t)(int16_t)MEM16(ecx);
        MEM32(esp+0xC)=eax;
        esi-=eax;
        fp_push((double)(int32_t)MEM32(esp+0xC));
        edi=POP32_VAL(esp);
        g_st_i64[0]=0;
        _st[0]=(double)MEMF(esp+0x10)-_st[0];
        _st[0]=fp_pc(_st[0]);
        MEM32(esp+0x10)=esi;
        esi=POP32_VAL(esp);
        g_st_i64[0]=0;
        _st[0]=_st[0]/(double)(int32_t)MEM32(esp+0xC);
        _st[0]=fp_pc(_st[0]);
        void_fpu_cmp=FPU_CMP(_st[0],(double)MEMF(0x00E0A7E4u));
        eax=curve_status(eax,void_fpu_cmp);
        if(!((eax>>8)&0x41u)) {
            fp_occupy(0); fp_pop();
            fp_push(*(float*)&MEM32(0x00E0A7E4u));
        } else {
            void_fpu_cmp=FPU_CMP(_st[0],(double)MEMF(0x00E0BE10u));
            eax=curve_status(eax,void_fpu_cmp);
            if(!RECOMP_PF(((eax>>8)&5u)<<24,24)) {
                fp_occupy(0); fp_pop();
                fp_push(*(float*)&MEM32(0x00E0BE10u));
            }
        }
        fp_push(*(float*)&MEM32(0x00E0A7E4u));
        eax=MEM32(esp+0x10);
        g_st_i64[0]=0; _st[0]-=_st[1]; _st[0]=fp_pc(_st[0]);
        /* ADDR, not MEMF: the lifted fmul keeps the memory NaN's payload. */
        g_st_i64[0]=0; _st[0]*=(double)*(float*)ADDR(ecx+2); _st[0]=fp_pc(_st[0]);
        fp_xch(1);
        g_st_i64[0]=0; _st[0]*=(double)*(float*)ADDR(edx+2); _st[0]=fp_pc(_st[0]);
        g_st_i64[1]=0; { double _v=fp_pop(); _st[0]+=_v; } _st[0]=fp_pc(_st[0]);
        { float _v=fp_f32(fp_pop()); *(float*)ADDR(eax)=_v; }
        esp+=8;
    }
    X87_CHECK_EXIT(0x00BF60E0u,0,0,0);
    esp+=12;
    RECOMP_EXIT_P(0xFFu);
}

static int curve_mode(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    int mode = void_native_mode_get(&cache, "native-curves", "[curve-native] mode=%d (cached for this process)");
    return mode;
}
void void_curve_native_word_dispatch(void)
{
    if(curve_mode())void_curve_native_word();else sub_00BF5F30();
}
void void_curve_native_scalar_dispatch(void)
{
    if(curve_mode())void_curve_native_scalar();else sub_00BF60E0();
}
