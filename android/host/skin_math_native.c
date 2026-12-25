/* Packed signed-word transforms and the CVBCombiner mesh region. Guest spills,
 * tables, staged saturation and normalization retain their exact results. */
#define RECOMP_GENERATED_CODE
#define RECOMP_LOCAL_REGS
#include "host.h"
#include <stdio.h>
#include "native_mode.h"
#include "skin_math_native.h"

extern void sub_00C68210(void);
extern void sub_00C682D0(void);
extern void sub_00C683E0(void);

typedef struct skin_matrix { uint64_t column[3]; } skin_matrix;
typedef struct skin_math_result {
    uint64_t mm[8];
    uint32_t coefficient, packed, third_weight;
} skin_math_result;
typedef struct skin_constants { uint64_t decode,pack; } skin_constants;

static inline uint64_t skin_matrix_product(const uint64_t axis[3],
        const skin_matrix *matrix, uint64_t product[3])
{
    for(unsigned component=0;component<3;component++)
        product[component]=mmx_pmulhw(axis[component],matrix->column[component]);
    return mmx_paddsw(mmx_paddsw(product[0],product[1]),product[2]);
}

static inline __attribute__((always_inline)) skin_math_result skin_transform_packed(unsigned bones,uint32_t packed,
        uint32_t constants,const uint32_t matrix_address[3],uint32_t frame,const uint64_t mm[8],
        const skin_constants *cached,const uint8_t *vertex_weights)
{
    skin_math_result result;
    result.mm[5]=mm[5];result.mm[6]=mm[6];
    uint64_t low_rgb=packed&0x00FFFFFFu;
    uint64_t decoded=mmx_psubw(mmx_punpcklbw(0,low_rgb),cached?cached->decode:MEM64(constants));
    uint64_t right=decoded>>16;
    uint64_t axis[3]={decoded,mmx_paddw(decoded<<16,decoded>>32),
                     mmx_paddw(decoded<<32,right)};

    /* Preserve the original guest read order: one column across all bones,
     * then the next column. No guest writes occur before the final output. */
    skin_matrix matrices[3];
    for(unsigned column=0;column<3;column++)
        for(unsigned bone=0;bone<bones;bone++)
            matrices[bone].column[column]=MEM64(matrix_address[bone]+column*8u);

    uint64_t products[3][3],transformed[3],weighted[3];
    for(unsigned bone=0;bone<bones;bone++)
        transformed[bone]=skin_matrix_product(axis,&matrices[bone],products[bone]);

    uint64_t combined=transformed[0];
    uint32_t weights[3]={0,0,0};
    if(bones>1) {
        for(unsigned bone=0;bone<bones;bone++)weights[bone]=vertex_weights?vertex_weights[bone]:MEM8(frame+0x20u+bone*8u);
        for(unsigned bone=0;bone<bones;bone++) {
            uint64_t coefficient=MEM64(0x010CD990u+weights[bone]*8u);
            weighted[bone]=mmx_pmulhw(mmx_psllw(transformed[bone],4),coefficient);
        }
        combined=mmx_paddsw(weighted[0],weighted[1]);
        if(bones==3)combined=mmx_paddsw(combined,weighted[2]);
        result.mm[5]=weighted[1];
        result.mm[6]=products[1][2];
    }

    uint64_t scaled=mmx_psllw(combined,3);
    uint64_t square_pairs=mmx_pmaddwd(scaled,scaled);
    uint64_t square_high=square_pairs>>32;
    uint64_t square_sum=mmx_paddd(square_pairs,square_high);
    uint32_t table_index=(uint32_t)square_sum>>18;
    uint32_t coefficient=MEM16(0x010CE990u+table_index*2u);
    uint64_t normalization=(uint64_t)coefficient*0x0001000100010001ull;
    uint64_t normalized=mmx_psllw(mmx_pmulhw(scaled,normalization),5);
    uint64_t bytes=mmx_psrlw(mmx_paddw(normalized,cached?cached->pack:MEM64(constants+8u)),8);
    uint64_t packed_bytes=mmx_packuswb(bytes,bytes);

    result.mm[0]=decoded;
    result.mm[1]=packed_bytes;
    result.mm[2]=normalization;
    result.mm[3]=square_high;
    result.mm[4]=bones==3?products[2][2]:right;
    result.mm[7]=bones==3?weighted[2]:low_rgb;
    result.coefficient=coefficient;
    result.packed=(packed&0xFF000000u)|(uint32_t)packed_bytes;
    result.third_weight=weights[2];
    return result;
}

/* Specialize the bounded kernel for each of the three exported arities. */
static inline __attribute__((always_inline)) void skin_math_entry(unsigned bones,uint32_t original)
{
    uint32_t _cf=0,_flag_k=FK_NONE,_flag_a=0,_flag_b=0;
    RECOMP_REGS_LOCALS
    RECOMP_ENTER(original);
    (void)_flag_k;
    esp-=8;
    PUSH32(esp,ebx);
    PUSH32(esp,esi);
    PUSH32(esp,edi);
    MEM32(esp+0x10)=edx;
    MEM32(esp+0xC)=ecx;
    uint32_t packed=MEM32(MEM32(esp+0x10));
    uint32_t matrices[3]={MEM32(esp+0x1C),0,0};
    if(bones>1)matrices[1]=MEM32(esp+0x24);
    if(bones==3)matrices[2]=MEM32(esp+0x2C);
    uint32_t constants=MEM32(esp+0x18);
    skin_math_result result=skin_transform_packed(bones,packed,constants,matrices,esp,g_mm,NULL,NULL);
    for(unsigned reg=0;reg<8;reg++)g_mm[reg]=result.mm[reg];
    eax=result.coefficient;
    ecx=result.packed;
    if(bones==3)edx=result.third_weight;
    /* Reload the actual guest spill: output may alias the saved frame. */
    esi=MEM32(esp+0xC);
    MEM32(esi)=ecx;
    edi=POP32_VAL(esp);
    esi=POP32_VAL(esp);
    ebx=POP32_VAL(esp);
    static const uint32_t returns[3]={12,24,32};
    esp+=8+returns[bones-1];
    RECOMP_EXIT_P(0x17u);
}

void void_skin_math_one(void){skin_math_entry(1,0x00C68210u);}
void void_skin_math_two(void){skin_math_entry(2,0x00C682D0u);}
void void_skin_math_three(void){skin_math_entry(3,0x00C683E0u);}

/* Same guest memory sequence as the leaf, without a guest call boundary.
 * The mesh caller keeps the 0x17 registers and MMX state locally until a
 * callback/yield. Callee-saved spills come from the published globals, just
 * as RECOMP_CALL_P(0x17) and RECOMP_REGS_LOCALS do in the production body. */
__attribute__((always_inline)) int void_skin_math_mesh(unsigned bones,skin_math_regs *r,uint64_t mm[8])
{
    static const uint32_t entries[3]={0x00C68210u,0x00C682D0u,0x00C683E0u};
#if defined(RECOMP_TRACE)
    g_cur_func=entries[bones-1];
    g_enter_trace[g_enter_idx++&(RECOMP_ENTER_SIZE-1)]=g_cur_func;
#elif defined(RECOMP_CALL_DIAG)
    g_cur_func=entries[bones-1];
#else
    (void)entries;
#endif
    uint32_t frame=r->sp-8u;
    PUSH32(frame,g_ebx);PUSH32(frame,g_esi);PUSH32(frame,g_edi);
    MEM32(frame+0x10)=r->d;MEM32(frame+0xC)=r->c;
    uint32_t packed=MEM32(MEM32(frame+0x10));
    uint32_t matrices[3]={MEM32(frame+0x1C),0,0};
    if(bones>1)matrices[1]=MEM32(frame+0x24);
    if(bones==3)matrices[2]=MEM32(frame+0x2C);
    uint32_t constants=MEM32(frame+0x18);
    skin_math_result result=skin_transform_packed(bones,packed,constants,matrices,frame,mm,NULL,NULL);
    for(unsigned reg=0;reg<8;reg++)mm[reg]=result.mm[reg];
    r->a=result.coefficient;r->c=result.packed;
    if(bones==3)r->d=result.third_weight;
    uint32_t destination=MEM32(frame+0xC);
    MEM32(destination)=r->c;
    /* Volatile guest reads remain observable even though the 0x17 exit does
     * not publish these three restored registers. */
    (void)POP32_VAL(frame);(void)POP32_VAL(frame);(void)POP32_VAL(frame);
    static const uint32_t returns[3]={12,24,32};
    r->sp=frame+8u+returns[bones-1];
    return 1;
}

static inline int skin_apart(uint64_t a,uint64_t an,uint64_t b,uint64_t bn)
{ return a+an<=b||b+bn<=a; }
static inline int skin_span(uint64_t a,uint64_t n)
{ return a+n<=0x100000000ull; }

#if defined(__aarch64__)
static inline int16x8_t skin_pair_high(int16x8_t a,int16x8_t b)
{
    return vcombine_s16(vshrn_n_s32(vmull_s16(vget_low_s16(a),vget_low_s16(b)),16),
        vshrn_n_s32(vmull_s16(vget_high_s16(a),vget_high_s16(b)),16));
}
static inline int16x8_t skin_pair_words(uint64_t a,uint64_t b)
{ return vcombine_s16(vcreate_s16(a),vcreate_s16(b)); }

/* Two independent MMX machines in the low/high halves. Narrow products before
 * each ordered saturating sum; square reductions wrap in 32 bits. No FP/NEON
 * floating arithmetic, doubling multiply, or reassociation is involved. */
static inline __attribute__((always_inline)) uint64_t skin_pair(unsigned bones,
        uint32_t p0,uint32_t p1,const uint32_t m0[3],const uint32_t m1[3],
        const uint8_t w0[3],const uint8_t w1[3],const skin_constants *constants)
{
    const uint64_t rgb=(p0&0xFFFFFFu)|((uint64_t)(p1&0xFFFFFFu)<<32);
    const int16x8_t decoded=vsubq_s16(vreinterpretq_s16_u16(vshll_n_u8(vcreate_u8(rgb),8)),
        skin_pair_words(constants->decode,constants->decode));
    const int16x8_t zero=vdupq_n_s16(0);
    const int16x8_t axis[3]={decoded,
        vaddq_s16(__builtin_shufflevector(decoded,zero,8,0,1,2,8,4,5,6),
                  __builtin_shufflevector(decoded,zero,2,3,8,8,6,7,8,8)),
        vaddq_s16(__builtin_shufflevector(decoded,zero,8,8,0,1,8,8,4,5),
                  __builtin_shufflevector(decoded,zero,1,2,3,8,5,6,7,8))};
    int16x8_t transformed[3];
    for(unsigned b=0;b<bones;b++) {
        int16x8_t product[3];
        for(unsigned c=0;c<3;c++)
            product[c]=skin_pair_high(axis[c],skin_pair_words(MEM64(m0[b]+8u*c),MEM64(m1[b]+8u*c)));
        transformed[b]=vqaddq_s16(vqaddq_s16(product[0],product[1]),product[2]);
        if(bones>1)transformed[b]=skin_pair_high(
            vreinterpretq_s16_u16(vshlq_n_u16(vreinterpretq_u16_s16(transformed[b]),4)),
            skin_pair_words(MEM64(0x010CD990u+8u*w0[b]),MEM64(0x010CD990u+8u*w1[b])));
    }
    int16x8_t combined=transformed[0];
    if(bones>1)combined=vqaddq_s16(combined,transformed[1]);
    if(bones==3)combined=vqaddq_s16(combined,transformed[2]);
    const int16x8_t scaled=vreinterpretq_s16_u16(vshlq_n_u16(vreinterpretq_u16_s16(combined),3));
    const uint32_t sum0=(uint32_t)vaddvq_s32(vmull_s16(vget_low_s16(scaled),vget_low_s16(scaled)));
    const uint32_t sum1=(uint32_t)vaddvq_s32(vmull_s16(vget_high_s16(scaled),vget_high_s16(scaled)));
    const uint16_t c0=MEM16(0x010CE990u+2u*(sum0>>18)),c1=MEM16(0x010CE990u+2u*(sum1>>18));
    const int16x8_t coefficient=vcombine_s16(vdup_n_s16((int16_t)c0),vdup_n_s16((int16_t)c1));
    const uint16x8_t normalized=vshlq_n_u16(vreinterpretq_u16_s16(skin_pair_high(scaled,coefficient)),5);
    const uint16x8_t bytes=vshrq_n_u16(vaddq_u16(normalized,
        vreinterpretq_u16_s16(skin_pair_words(constants->pack,constants->pack))),8);
    const uint64_t packed=vget_lane_u64(vreinterpret_u64_u8(vmovn_u16(bytes)),0);
    return packed|(p0&0xFF000000u)|((uint64_t)(p1&0xFF000000u)<<32);
}

static inline __attribute__((always_inline)) void skin_homogeneous(unsigned bones,uint32_t n,
        uint32_t first,uint32_t indices,uint32_t weights,uint32_t matrices,uint32_t out,
        uint32_t normal,uint32_t constants,const skin_constants *cached)
{
    for(uint32_t i=0;i<n;i+=2u) {
        const uint32_t record=weights+24u*MEM16(i?indices+2u*i:first);
        uint32_t m[3]={matrices+24u*MEM8(record+20),0,0};
        uint8_t w[3]={0,0,0};
        if(bones>1) {
            m[1]=matrices+24u*MEM8(record+21);
            for(unsigned k=0;k<bones;k++)w[k]=MEM8(record+16u+k);
        }
        if(bones==3)m[2]=matrices+24u*MEM8(record+22);
        unsigned vertices=1;
        if(i+1u<n) {
            const uint32_t record1=weights+24u*MEM16(indices+2u*(i+1u));
            uint32_t m1[3]={matrices+24u*MEM8(record1+20),0,0};
            uint8_t w1[3]={0,0,0};
            if(bones>1) {
                m1[1]=matrices+24u*MEM8(record1+21);
                for(unsigned k=0;k<bones;k++)w1[k]=MEM8(record1+16u+k);
            }
            if(bones==3)m1[2]=matrices+24u*MEM8(record1+22);
            MEM64(out+4u*i)=skin_pair(bones,MEM32(normal+20u*i),MEM32(normal+20u*(i+1u)),m,m1,w,w1,cached);
            vertices=2;
        } else {
            skin_math_result result=skin_transform_packed(bones,MEM32(normal+20u*i),constants,m,0,g_mm,cached,w);
            MEM32(out+4u*i)=result.packed;
        }
#if defined(RECOMP_TRACE) || defined(RECOMP_CALL_DIAG)
        static const uint32_t entries[3]={0x00C68210u,0x00C682D0u,0x00C683E0u};
        g_cur_func=entries[bones-1];
#ifdef RECOMP_TRACE
        for(unsigned k=0;k<vertices;k++)g_enter_trace[g_enter_idx++&(RECOMP_ENTER_SIZE-1)]=g_cur_func;
#endif
#else
        (void)vertices;
#endif
    }
}

/* ---- Every vertex of a mesh, whatever its bone count. A real mesh mixes one, two and three bones, so the
 * pair kernel above (one count for the whole mesh) never took one of a battle's meshes. Each vertex is
 * transformed by its own count in one 64-bit register; the length and the packing, the same for all, are
 * done four at a time. The caller has proved that no range wraps and that the output overlaps nothing that
 * is read, so the order of the vertices is free. Integers only: the truncations, wraps and saturations of
 * skin_transform_packed, in its order. */
static inline __attribute__((always_inline)) int16x4_t skin_high(int16x4_t a,int16x4_t b)
{ return vshrn_n_s32(vmull_s16(a,b),16); }
static inline __attribute__((always_inline)) int16x4_t skin_words(const uint8_t *p)
{ int16x4_t v; memcpy(&v,p,8); return v; }
/* One bone's product: three columns, saturating in the original order. */
static inline __attribute__((always_inline)) int16x4_t skin_bone(const int16x4_t axis[3],const uint8_t *matrix)
{
    return vqadd_s16(vqadd_s16(skin_high(axis[0],skin_words(matrix)),skin_high(axis[1],skin_words(matrix+8))),
        skin_high(axis[2],skin_words(matrix+16)));
}
static inline __attribute__((always_inline)) int16x4_t skin_weighted(int16x4_t v,const uint8_t *weight)
{ return skin_high(vshl_n_s16(v,4),skin_words(weight)); }
/* Two vertices: length from the table, scale, round, top bytes. */
static inline __attribute__((always_inline)) uint8x8_t skin_scale(int16x8_t v,const uint8_t *table,
        uint32_t i0,uint32_t i1,int16x8_t pack)
{
    int16_t c0,c1;
    memcpy(&c0,table+2u*i0,2);memcpy(&c1,table+2u*i1,2);
    const int32x4_t lo=vmull_n_s16(vget_low_s16(v),c0),hi=vmull_n_s16(vget_high_s16(v),c1);
    const int16x8_t high=vuzp2q_s16(vreinterpretq_s16_s32(lo),vreinterpretq_s16_s32(hi));
    return vreinterpret_u8_s8(vaddhn_s16(vshlq_n_s16(high,5),pack));
}

static __attribute__((noinline)) void skin_vertices(uint32_t n,uint32_t first,uint32_t indices,uint32_t weights,
        uint32_t matrices,uint32_t out,uint32_t normal,const skin_constants *constants,uint32_t last[3])
{
    enum { BLOCK=64 };                               /* 16 bytes a vertex: the block stays in the first cache */
    int16x4_t sum[BLOCK+4]; uint32_t colour[BLOCK+4];
    const uint8_t *index=GPTR(indices),*records=(const uint8_t *)GPTR(weights)+16,*bones=GPTR(matrices),
        *source=GPTR(normal),*factors=GPTR(0x010CD990u),*lengths=GPTR(0x010CE990u);
    uint8_t *target=GPTR(out);
    const int16x4_t decode=vcreate_s16(constants->decode),zero=vdup_n_s16(0);
    const int16x8_t pack=vcombine_s16(vcreate_s16(constants->pack),vcreate_s16(constants->pack));
    const uint8x8_t rgb=vcreate_u8(0x00FFFFFFull);
    const uint32x4_t alpha=vdupq_n_u32(0xFF000000u);
    uint32_t last1=UINT32_MAX,last2=UINT32_MAX,last3=UINT32_MAX;
#if defined(RECOMP_TRACE) || defined(RECOMP_CALL_DIAG)
    static const uint32_t entries[3]={0x00C68210u,0x00C682D0u,0x00C683E0u};
    const uint32_t enter1=entries[0],enter2=entries[1],enter3=entries[2];
    uint32_t entered=enter1;
#ifdef RECOMP_TRACE
    uint32_t enter=g_enter_idx;
#endif
#define SKIN_ENTER(k) entered=enter##k
#else
#define SKIN_ENTER(k) ((void)0)
#endif
    uint16_t chosen;
    memcpy(&chosen,GPTR(first),2);                   /* vertex 0 has its own index pointer */
    for(uint32_t at=0;at<n;at+=BLOCK) {
        const uint32_t count=n-at<BLOCK?n-at:BLOCK;
        for(uint32_t k=0;k<count;k++,source+=20) {
            uint64_t record;                         /* three weights, 0, three bones, 0 */
            memcpy(&record,records+24ull*chosen,8);
            uint32x2_t packed=vld1_dup_u32((const uint32_t *)source);
            vst1_lane_u32(&colour[k],packed,0);
            index+=2;if(at+k+1u<n)memcpy(&chosen,index,2);
            const int16x4_t v=vsub_s16(vget_low_s16(vreinterpretq_s16_u16(vshll_n_u8(
                vand_u8(vreinterpret_u8_u32(packed),rgb),8))),decode);
            const int16x4_t axis[3]={v,vadd_s16(vext_s16(zero,v,3),vext_s16(v,zero,2)),
                vadd_s16(vext_s16(zero,v,2),vext_s16(v,zero,1))};
            int16x4_t r=skin_bone(axis,bones+24ull*(record>>32&255u));
            if(__builtin_expect(!(record&0xFF00u),1)) {last1=at+k;SKIN_ENTER(1);}
            else {
                r=vqadd_s16(skin_weighted(r,factors+8ull*(record&255u)),
                    skin_weighted(skin_bone(axis,bones+24ull*(record>>40&255u)),factors+8ull*(record>>8&255u)));
                if(!(record&0xFF0000u)) {last2=at+k;SKIN_ENTER(2);}
                else {
                    r=vqadd_s16(r,skin_weighted(skin_bone(axis,bones+24ull*(record>>48&255u)),
                        factors+8ull*(record>>16&255u)));
                    last3=at+k;SKIN_ENTER(3);
                }
            }
#ifdef RECOMP_TRACE
            g_enter_trace[enter++&(RECOMP_ENTER_SIZE-1)]=entered;
#endif
            sum[k]=r;
        }
        for(uint32_t k=count;k&3u;k++) {sum[k]=zero;colour[k]=0;}
        for(uint32_t k=0;k<count;k+=4,target+=16) {
            const int16x8_t a=vshlq_n_s16(vld1q_s16((const int16_t *)&sum[k]),3),
                b=vshlq_n_s16(vld1q_s16((const int16_t *)&sum[k+2]),3);
            const int32x4_t pa=vpaddq_s32(vmull_s16(vget_low_s16(a),vget_low_s16(a)),vmull_high_s16(a,a)),
                pb=vpaddq_s32(vmull_s16(vget_low_s16(b),vget_low_s16(b)),vmull_high_s16(b,b));
            const uint64x2_t slot=vreinterpretq_u64_u32(vshrq_n_u32(vreinterpretq_u32_s32(vpaddq_s32(pa,pb)),18));
            const uint64_t s0=vgetq_lane_u64(slot,0),s1=vgetq_lane_u64(slot,1);
            const uint8x16_t scaled=vcombine_u8(skin_scale(a,lengths,(uint32_t)s0,(uint32_t)(s0>>32),pack),
                skin_scale(b,lengths,(uint32_t)s1,(uint32_t)(s1>>32),pack));
            const uint32x4_t value=vorrq_u32(vreinterpretq_u32_u8(scaled),vandq_u32(vld1q_u32(&colour[k]),alpha));
            if(__builtin_expect(count-k>=4u,1))vst1q_u8(target,vreinterpretq_u8_u32(value));
            else memcpy(target,&value,4u*(count-k));  /* the tail alone: a call with a size known only here */
        }
    }
#undef SKIN_ENTER
#if defined(RECOMP_TRACE) || defined(RECOMP_CALL_DIAG)
    g_cur_func=entered;
#ifdef RECOMP_TRACE
    g_enter_idx=enter;
#endif
#endif
    last[0]=last1;last[1]=last2;last[2]=last3;
}

/* The file skin-vertices-original with 1: the pair kernel or the one-by-one loop, as before. */
static int skin_vertices_original(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    return void_native_mode_get(&cache, "skin-vertices-original", "[skin-vertices] original=%d (cached for this process)");
}
#endif

/* A whole mesh with no yield and no write/read aliases. Each leaf writes one
 * contiguous 8/11/13-DWORD frame. Retain the last call of each arity, including
 * deeper slots left by an earlier three-bone vertex, and replay their frames
 * before the next guest callback. Overlaps use the literal
 * fused path above, which keeps the original read/write order. */
int void_skin_math_batch(skin_mesh_regs *r,uint32_t scratch)
{
    const uint32_t S=r->call.sp,n=r->call.a;
    if(S<52u||!skin_span(S,0x60)||!n||n>(1u<<24)||r->si) return 0;
    if(recomp_yield_hook&&(uint64_t)g_backedges+n>=RECOMP_YIELD_EVERY) return 0;
    const uint32_t next=MEM32(S+0x44),head=MEM32(S+0x48);
    if(!skin_span(r->b,4)||!skin_span(next,4)||!skin_span(head,4))return 0;
    const uint32_t first=MEM32(r->b),indices=MEM32(next),matrices=MEM32(head);
    const uint32_t out=MEM32(scratch),weights=MEM32(S+0x40);
    const uint64_t input_base=MEM32(S+0x30),normal=input_base+8u;
    const uint64_t frame=S-52u,frame_size=52u+0x60u,bytes=4ull*n;
    if(!skin_span(first,2)||!skin_span(indices,2ull*n)||!skin_span(out,bytes)||
       !skin_apart(out,bytes,frame,frame_size))return 0;
    const uint8_t *list=GPTR(indices);
    uint16_t top=MEM16(first);                       /* 16-bit lanes: the compiler takes sixteen at a time */
    for(uint32_t i=1;i<n;i++) {
        uint16_t index;memcpy(&index,list+2u*i,2);
        if(index>top)top=index;
    }
    const uint32_t maximum=top;
    const uint64_t reads[][2]={{r->b,4},{next,4},{head,4},{first,2},
        {indices,2ull*n},{weights,24ull*(maximum+1u)},{matrices,256u*24u},
        {normal,20ull*(n-1u)+4u},{0x010CE990u,0x8000},{0x010CD990u,0x800},
        {scratch,8}};
    for(unsigned i=0;i<sizeof reads/sizeof reads[0];i++)
        if(!skin_span(reads[i][0],reads[i][1])||
           !skin_apart(out,bytes,reads[i][0],reads[i][1])||
           !skin_apart(frame,frame_size,reads[i][0],reads[i][1]))return 0;
    const uint32_t constants=S+0x14u;
    const skin_constants cached={MEM64(constants),MEM64(constants+8u)};
    uint32_t last[3]={UINT32_MAX,UINT32_MAX,UINT32_MAX};
    unsigned homogeneous=0,done=0;
#if defined(__aarch64__)
    const int original=skin_vertices_original();
    /* Stop at the first differing arity. Mixed meshes avoid speculative loads
     * of the next vertex; uniform meshes enter one specialized NEON loop. */
    for(uint32_t i=0;i<n;i++) {
        const uint32_t record=weights+24u*MEM16(i?indices+2u*i:first);
        const unsigned bones=!MEM8(record+17)?1:!MEM8(record+18)?2:3;
        if(!original&&bones!=1){homogeneous=0;break;}   /* pairs win only where every vertex has one bone */
        if(!i)homogeneous=bones;
        else if(bones!=homogeneous){homogeneous=0;break;}
    }
    if(homogeneous) {
        if(homogeneous==1)skin_homogeneous(1,n,first,indices,weights,matrices,out,(uint32_t)normal,constants,&cached);
        else if(homogeneous==2)skin_homogeneous(2,n,first,indices,weights,matrices,out,(uint32_t)normal,constants,&cached);
        else skin_homogeneous(3,n,first,indices,weights,matrices,out,(uint32_t)normal,constants,&cached);
        last[homogeneous-1]=n-1u;
        done=1;
    } else if(!original) {
        skin_vertices(n,first,indices,weights,matrices,out,(uint32_t)normal,&cached,last);
        done=1;
    }
#endif
    if(!done)
    for(uint32_t i=0;i<n;i++) {
        const uint32_t index=MEM16(i?indices+2u*i:first);
        const uint32_t record=weights+24u*index;
        const uint8_t w[3]={MEM8(record+16),MEM8(record+17),MEM8(record+18)};
        const unsigned bones=!w[1]?1:!w[2]?2:3;
        uint32_t m[3]={matrices+24u*MEM8(record+20),0,0};
        if(bones>1)m[1]=matrices+24u*MEM8(record+21);
        if(bones==3)m[2]=matrices+24u*MEM8(record+22);
        const uint32_t source=(uint32_t)normal+20u*i;
        skin_math_result result;
        const uint32_t packed=MEM32(source);
        if(bones==1)result=skin_transform_packed(1,packed,constants,m,0,g_mm,&cached,w);
        else if(bones==2)result=skin_transform_packed(2,packed,constants,m,0,g_mm,&cached,w);
        else result=skin_transform_packed(3,packed,constants,m,0,g_mm,&cached,w);
        last[bones-1]=i;
#if defined(RECOMP_TRACE) || defined(RECOMP_CALL_DIAG)
        static const uint32_t entries[3]={0x00C68210u,0x00C682D0u,0x00C683E0u};
        g_cur_func=entries[bones-1];
#ifdef RECOMP_TRACE
        g_enter_trace[g_enter_idx++&(RECOMP_ENTER_SIZE-1)]=g_cur_func;
#endif
#endif
        MEM32(out+4u*i)=result.packed;
    }
    uint64_t mm[8];for(unsigned k=0;k<8;k++)mm[k]=g_mm[k];
    uint32_t weighted=last[1];
    if(weighted==UINT32_MAX||(last[2]!=UINT32_MAX&&last[2]>weighted))weighted=last[2];
    /* Only the last call of each arity can contribute a surviving frame slot.
     * Replay those at most three frames in order; reconstruct MMX from the
     * last weighted vertex and the final vertex (one-bone preserves MM5/6). */
    for(unsigned replay=0;replay<3;replay++) {
        unsigned kind=0;
        for(unsigned k=1;k<3;k++)if(last[k]<last[kind])kind=k;
        const uint32_t i=last[kind];
        if(i==UINT32_MAX)break;
        last[kind]=UINT32_MAX;
        const unsigned bones=kind+1;
        const uint32_t index=MEM16(i?indices+2u*i:first),record=weights+24u*index;
        const uint8_t w[3]={MEM8(record+16),MEM8(record+17),MEM8(record+18)};
        uint32_t m[3]={matrices+24u*MEM8(record+20),0,0};
        if(bones>1)m[1]=matrices+24u*MEM8(record+21);
        if(bones==3)m[2]=matrices+24u*MEM8(record+22);
        const uint32_t dest=out+4u*i,source=(uint32_t)normal+20u*i;
        uint32_t slots[13];
        const unsigned words=bones==1?8:bones==2?11:13,at=13-words;
        slots[at]=g_edi;slots[at+1]=g_esi;slots[at+2]=g_ebx;
        slots[at+3]=dest;slots[at+4]=source;slots[at+5]=RECOMP_RETADDR;
        slots[at+6]=constants;slots[at+7]=m[0];
        if(bones>1) {
            slots[at+8]=(m[1]&0xFFFFFF00u)|w[0];slots[at+9]=m[1];
            slots[at+10]=((i?next:r->b)&0xFFFFFF00u)|w[1];
        }
        if(bones==3) {slots[11]=m[2];slots[12]=(weights&0xFFFFFF00u)|w[2];}
        for(unsigned k=at;k<13;k++)MEM32(S-52u+4u*k)=slots[k];
        if(i==weighted||i==n-1u) {
            skin_math_result result=skin_transform_packed(bones,MEM32(source),constants,m,0,mm,&cached,w);
            for(unsigned k=0;k<8;k++)mm[k]=result.mm[k];
            if(i==n-1u) {
                r->call.a=result.coefficient;r->call.c=result.packed;
                r->call.d=bones==3?w[2]:source;
            }
        }
    }
    for(unsigned k=0;k<8;k++)g_mm[k]=mm[k];
    g_backedges+=n;
    r->b=next;r->bp=out;r->si=n;r->di=MEM32(S+0x10);
    return 1;
}

static int skin_math_mode(void)
{
    static void_native_mode_cache cache = VOID_NATIVE_MODE_CACHE_INIT;
    int mode = void_native_mode_get(&cache, "native-skin-math", "[skin-math-native] mode=%d (cached for this process)");
    return mode;
}
void void_skin_math_one_dispatch(void){if(skin_math_mode())void_skin_math_one();else sub_00C68210();}
void void_skin_math_two_dispatch(void){if(skin_math_mode())void_skin_math_two();else sub_00C682D0();}
void void_skin_math_three_dispatch(void){if(skin_math_mode())void_skin_math_three();else sub_00C683E0();}
