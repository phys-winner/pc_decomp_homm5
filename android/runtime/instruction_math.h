#ifndef LIFT32_INSTRUCTION_MATH_H
#define LIFT32_INSTRUCTION_MATH_H

/* Byte accesses are defined for every x86 alignment, including plain-memory builds. */
static inline uint64_t lift32_read(uintptr_t memory, unsigned bytes) {
#if defined(RECOMP_X87_LEAN) && defined(RECOMP_PLAIN_MEMORY)
    uint64_t value=0;
    __builtin_memcpy(&value,(const void *)memory,bytes);
    return value;
#else
    const volatile uint8_t *p=(const volatile uint8_t *)memory;
    uint64_t value=0;
    for(unsigned i=0;i<bytes;i++) value |= (uint64_t)p[i]<<(8*i);
    return value;
#endif
}
static inline void lift32_write(uintptr_t memory, uint64_t value, unsigned bytes) {
#if defined(RECOMP_X87_LEAN) && defined(RECOMP_PLAIN_MEMORY)
    __builtin_memcpy((void *)memory,&value,bytes);
#else
    volatile uint8_t *p=(volatile uint8_t *)memory;
    for(unsigned i=0;i<bytes;i++) p[i]=(uint8_t)(value>>(8*i));
#endif
}

/* No signed dividend shifts, signed division, or writes before #DE checks. */
void void_lift_trap(uint32_t address, const char *instruction);
static inline void lift32_divide(uint32_t *ax, uint32_t *dx, uint32_t divisor,
                                 unsigned bytes, unsigned sign, uint32_t pc) {
    unsigned bits = bytes * 8;
    uint64_t mask = UINT64_MAX >> (64-bits), d = divisor & mask;
    uint64_t lo = *ax & mask, hi = bytes == 1 ? (*ax >> 8) & 255 : *dx & mask;
    unsigned nn = sign && (hi >> (bits-1)), nd = sign && (d >> (bits-1));
    if (nn) { lo = (-lo) & mask; hi = (~hi + (lo == 0)) & mask; }
    if (nd) d = (-d) & mask;
    if (!d) { void_lift_trap(pc, "divide: #DE zero divisor"); return; }
    uint64_t n = (hi << bits) | lo, q = n/d, r = n%d;
    uint64_t limit = sign ? (UINT64_C(1) << (bits-1)) - (nn == nd) : mask;
    if (q > limit) { void_lift_trap(pc, "divide: #DE quotient overflow"); return; }
    if (nn != nd) q = -q;
    if (nn) r = -r;
    if (bytes == 1) *ax = (*ax & 0xffff0000u) | ((r & 255) << 8) | (q & 255);
    else if (bytes == 2) {
        *ax = (*ax & 0xffff0000u) | (q & 65535);
        *dx = (*dx & 0xffff0000u) | (r & 65535);
    } else { *ax = (uint32_t)q; *dx = (uint32_t)r; }
}
static inline int64_t lift32_signed(uint32_t v, unsigned bits) {
    uint64_t mask = UINT64_MAX >> (64-bits), u = v & mask;
    return (u & (UINT64_C(1) << (bits-1))) ? -(int64_t)((-u)&mask) : (int64_t)u;
}
static inline uint64_t lift32_imul(uint32_t a, uint32_t b, unsigned bits, uint32_t *ov) {
    int64_t r = lift32_signed(a,bits) * lift32_signed(b,bits);
    int64_t limit = INT64_C(1) << (bits-1);
    *ov = r < -limit || r >= limit;
    return (uint64_t)r;
}
static inline uint64_t lift32_mmx_pmaxsw(uint64_t a, uint64_t b) {
    uint64_t r=0;
    for(unsigned i=0;i<4;i++) {
        int16_t x=(int16_t)(a>>(16*i)), y=(int16_t)(b>>(16*i));
        r |= (uint64_t)(uint16_t)(x>y?x:y) << (16*i);
    }
    return r;
}

/* Integer conversions use the IEEE encoding, independent of host RC. */
static inline uint64_t lift32_fist_detail(double v, unsigned bits, uint16_t cw, unsigned chop, unsigned *status) {
    *status=0;
    uint64_t raw; memcpy(&raw, &v, 8);
    unsigned neg = raw >> 63, exp = (raw >> 52) & 2047;
    uint64_t frac = raw & UINT64_C(0xfffffffffffff), mag = 0, lost = 0, half = 1;
    int e = (int)exp - 1023;
    if (exp == 2047 || e > 63) { *status=1; return UINT64_C(1) << (bits-1); }
    if (e < 0) {
        lost = exp || frac;
        if (e == -1) { lost = frac ? 3 : 2; half = 2; }
    } else {
        uint64_t mant = frac | UINT64_C(0x10000000000000);
        if (e >= 52) mag = mant << (e-52);
        else { unsigned shift = 52-e; mag = mant >> shift;
            lost = mant & ((UINT64_C(1) << shift)-1); half = UINT64_C(1) << (shift-1); }
    }
    unsigned rc = chop ? 3 : (cw >> 10) & 3;
    unsigned increment=lost && (rc == 0 ? lost > half || (lost == half && (mag&1)) :
                 rc == 1 ? neg : rc == 2 ? !neg : 0);
    if (increment) ++mag;
    if (mag > (UINT64_C(1) << (bits-1)) - !neg) { *status=1; return UINT64_C(1) << (bits-1); }
    if (lost) *status=0x20 | (increment ? 0x200 : 0);
    return neg ? -mag : mag;
}
static inline uint64_t lift32_fist(double v, unsigned bits, uint16_t cw, unsigned chop) {
#if defined(RECOMP_X87_LEAN) && defined(__aarch64__)
    double r;
    unsigned rc = chop ? 3 : (cw >> 10) & 3;
    switch (rc) {
    case 0: __asm__("frintn %d0, %d1" : "=w"(r) : "w"(v)); break;
    case 1: __asm__("frintm %d0, %d1" : "=w"(r) : "w"(v)); break;
    case 2: __asm__("frintp %d0, %d1" : "=w"(r) : "w"(v)); break;
    default: __asm__("frintz %d0, %d1" : "=w"(r) : "w"(v)); break;
    }
    double limit = bits == 16 ? 0x1p15 : bits == 32 ? 0x1p31 : 0x1p63;
    if (!(r >= -limit && r < limit)) return UINT64_C(1) << (bits-1);
    int64_t q;
    __asm__("fcvtzs %x0, %d1" : "=r"(q) : "w"(r));
    return (uint64_t)q;
#else
    unsigned status; return lift32_fist_detail(v,bits,cw,chop,&status);
#endif
}
static inline uint64_t lift32_fist_st0(double v, int64_t shadow, unsigned bits,
                                     uint16_t cw, unsigned chop) {
    if (bits==64 && shadow && v==(double)shadow) return (uint64_t)shadow;
    return lift32_fist(v,bits,cw,chop);
}
extern uint16_t g_fpu_sw;
static inline void lift32_clear_c1(void);
static inline double lift32_invalid_scale(void) {
    g_fpu_sw |= 1; lift32_clear_c1(); return copysign(NAN,-1.0);
}
static inline double lift32_fscale(double x, double y) {
    if (isnan(x) || isnan(y)) return x+y;
    if (isinf(y)) {
        if (y > 0) return x == 0 ? lift32_invalid_scale() : copysign(INFINITY,x);
        return isinf(x) ? lift32_invalid_scale() : copysign(0.0,x);
    }
    if (x == 0 || isinf(x)) return x;
    /* A finite binary64 needs at most 2099 exponent steps. */
    int n = y > 4096 ? 4096 : y < -4096 ? -4096 : (int)y;
    return scalbn(x,n);
}

/* g_fp_top is the existing logical depth; bias preserves physical TOP after
 * FLDENV/FRSTOR even when physical tags are non-contiguous. */
extern uint16_t g_fpu_sw, g_fpu_tw;
extern unsigned g_fpu_top_bias;
static inline unsigned lift32_top(void) { return (g_fpu_top_bias-(unsigned)g_fp_top)&7; }
static inline uint16_t lift32_status_depth(int depth) {
    unsigned c = void_fpu_cmp >= 0x10000 ? void_fpu_cmp & 0x4700 :
        void_fpu_cmp == 2 ? 0x4500 : void_fpu_cmp < 0 ? 0x100 : void_fpu_cmp == 0 ? 0x4000 : 0;
    uint16_t sw=(g_fpu_sw & ~0xff80u) | c | (((g_fpu_top_bias-(unsigned)depth)&7)<<11);
    if ((sw & 63) & ~g_fpu_cw) sw |= 0x8080;
    return sw;
}
static inline uint16_t lift32_status(void) {
    unsigned c = void_fpu_cmp >= 0x10000 ? void_fpu_cmp & 0x4700 :
        void_fpu_cmp == 2 ? 0x4500 : void_fpu_cmp < 0 ? 0x100 : void_fpu_cmp == 0 ? 0x4000 : 0;
    uint16_t sw=(g_fpu_sw & ~0xff80u) | c | (lift32_top()<<11);
    if ((sw & 63) & ~g_fpu_cw) sw |= 0x8080;
    return sw;
}
static inline void lift32_fnclex(void) { g_fpu_sw &= ~0x80ffu; }
static inline void lift32_clear_c1(void) {
#if !defined(RECOMP_X87_LEAN) || defined(RECOMP_X87_OBSERVED_STATUS)
    g_fpu_sw &= ~0x200u;
    if(void_fpu_cmp>=0x10000)void_fpu_cmp &= ~0x200;
#endif
}
static inline void lift32_occupy(uint16_t *tags,int *depth,unsigned *bias,unsigned index) {
#ifdef RECOMP_X87_LEAN
    (void)tags; (void)depth; (void)bias; (void)index;
#ifdef RECOMP_X87_OBSERVED_STATUS
    lift32_clear_c1();
#endif
#else
    unsigned p=(*bias-(unsigned)*depth+index)&7;
    if(((*tags>>(2*p))&3)==3) { ++*depth; *bias=(*bias+1)&7; }
    *tags &= ~(3u<<(2*p));
    lift32_clear_c1();
#endif
}
#ifdef RECOMP_X87_LEAN
#ifdef RECOMP_X87_OBSERVED_STATUS
#define fp_occupy(i) lift32_clear_c1()
#else
#define fp_occupy(i) ((void)0)
#endif
#else
#define fp_occupy(i) lift32_occupy(&g_fpu_tw,&_fp_top,&g_fpu_top_bias,(i))
#endif
static inline void lift32_shadow_sign(int64_t *slot, unsigned absolute) {
    lift32_clear_c1();
    int64_t s=*slot;
    if (s!=INT64_MIN && (!absolute || s<0)) *slot=-s;
}
static inline uint64_t lift32_fist_status(double v, int64_t shadow, unsigned bits,
                                        uint16_t cw, unsigned chop) {
#if defined(RECOMP_X87_LEAN) && !defined(RECOMP_X87_OBSERVED_STATUS)
    return lift32_fist_st0(v,shadow,bits,cw,chop);
#else
    unsigned status=0;
    uint64_t q;
#ifndef RECOMP_X87_LEAN
    if (((g_fpu_tw>>(2*lift32_top()))&3)==3) {
        status=0x41; q=UINT64_C(1)<<(bits-1);
    } else
#endif
    if (bits==64 && shadow && v==(double)shadow) q=(uint64_t)shadow;
    else q=lift32_fist_detail(v,bits,cw,chop,&status);
    uint16_t sw=(lift32_status() & ~0x200u) | status;
    g_fpu_sw=sw; void_fpu_cmp=0x10000|(sw&0x4700);
    return q;
#endif
}
static inline void lift32_fninit(void) {
    /* FINIT changes metadata, never the physical register file. */
    unsigned top=lift32_top();
    double values[8]; int64_t shadows[8];
    memcpy(values,g_st,sizeof values); memcpy(shadows,g_st_i64,sizeof shadows);
    for(unsigned p=0;p<8;p++) {
        unsigned i=(p-top)&7;
        g_st[p]=values[i]; g_st_i64[p]=shadows[i];
    }
    g_fpu_cw=0x037f; g_fpu_sw=0; g_fpu_tw=0xffff; g_fpu_top_bias=0;
    g_fp_top=0; void_fpu_cmp=1;
#ifdef LIFT32_CONTROL_CHANGED
    LIFT32_CONTROL_CHANGED();
#endif
}
static inline uint16_t lift32_tags(void) {
#ifdef RECOMP_X87_LEAN
    uint16_t tags=0xffff;
    unsigned count=g_fp_top <= 0 ? 0 : g_fp_top < 8 ? (unsigned)g_fp_top : 8;
    for (unsigned i=0;i<count;i++) {
        unsigned p=(lift32_top()+i)&7;
        double v=g_st[i];
        unsigned tag = v == 0 ? 1 : !isfinite(v) ? 2 : 0;
        tags=(tags&~(3u<<(2*p))) | (tag<<(2*p));
    }
    return tags;
#else
    uint16_t tags=g_fpu_tw;
    for (unsigned i=0;i<8;i++) {
        unsigned p=(lift32_top()+i)&7;
        if (((tags>>(2*p))&3)==3) continue;
        double v=g_st[i];
        unsigned tag = v == 0 ? 1 : !isfinite(v) ? 2 : 0;
        tags=(tags&~(3u<<(2*p))) | (tag<<(2*p));
    }
    return tags;
#endif
}
static inline void lift32_store_register(uint8_t *p, unsigned i) {
    int64_t s=g_st_i64[i];
    if (s && g_st[i]==(double)s) {
        uint64_t mag=s<0?-(uint64_t)s:(uint64_t)s;
        unsigned e=0;
        for(uint64_t t=mag;t>>=1;)++e;
        uint64_t mant=mag<<(63-e);
        uint16_t se=(s<0?0x8000:0)|(16383+e);
        memcpy(p,&mant,8);memcpy(p+8,&se,2);
    } else fp_st80(p,g_st[i]);
}
static inline int64_t lift32_load_shadow(const uint8_t *p) {
    uint64_t mant;uint16_t se;memcpy(&mant,p,8);memcpy(&se,p+8,2);
    int e=(se&0x7fff)-16383;
    if(e<0 || e>63 || !(mant>>63))return 0;
    unsigned shift=63-e;
    if(shift && (mant&((UINT64_C(1)<<shift)-1)))return 0;
    uint64_t mag=mant>>shift;
    if(se&0x8000) {
        if(mag>UINT64_C(0x8000000000000000))return 0;
        return mag==UINT64_C(0x8000000000000000)?INT64_MIN:-(int64_t)mag;
    }
    return mag<=INT64_MAX?(int64_t)mag:0;
}
/* ADDR() is an integer host address in both runtime headers. */
int void_lift32_span(uintptr_t memory, unsigned bytes, unsigned write, uint32_t pc);
static inline void lift32_env(uintptr_t memory, unsigned operand16, unsigned load, unsigned regs, uint32_t pc) {
    uint8_t *p=(uint8_t*)memory;
    unsigned step=operand16?2:4, size=operand16?14:28;
    if (!void_lift32_span(memory,size+(regs?80:0),!load,pc)) return;
    if (load) {
        unsigned previous_top=lift32_top();
        uint16_t sw,tw;
        memcpy(&g_fpu_cw,p,2); memcpy(&sw,p+step,2); memcpy(&tw,p+2*step,2);
#ifdef LIFT32_CONTROL_CHANGED
        LIFT32_CONTROL_CHANGED();
#endif
        unsigned next_top=(sw>>11)&7;
        if (!regs && next_top!=previous_top) {
            /* FLDENV changes TOP without changing physical register payloads.
             * Our array is logical ST(i), so rotate the view and its shadows. */
            double values[8];int64_t shadows[8];
            memcpy(values,g_st,sizeof values);memcpy(shadows,g_st_i64,sizeof shadows);
            for(unsigned i=0;i<8;i++) {
                unsigned from=(i+next_top-previous_top)&7;
                g_st[i]=values[from];g_st_i64[i]=shadows[from];
            }
        }
        g_fpu_sw=sw; g_fpu_tw=tw; void_fpu_cmp=0x10000|(sw&0x4700);
        int depth=0;
        for(unsigned i=0;i<8;i++) depth+=((tw>>(2*i))&3)!=3;
        g_fp_top=depth; g_fpu_top_bias=((sw>>11)+depth)&7;
        if(regs) for(unsigned i=0;i<8;i++) {
            g_st[i]=fp_ld80(p+size+10*i); g_st_i64[i]=lift32_load_shadow(p+size+10*i);
        }
    } else {
        uint16_t sw=lift32_status(),tw=lift32_tags();
        memset(p,0,size);
        if (!operand16) { p[2]=p[3]=p[6]=p[7]=p[10]=p[11]=p[26]=p[27]=255; }
        memcpy(p,&g_fpu_cw,2); memcpy(p+step,&sw,2); memcpy(p+2*step,&tw,2);
        if(regs) {
            for(unsigned i=0;i<8;i++) lift32_store_register(p+size+10*i,i);
            lift32_fninit();
        } else g_fpu_cw |= 0x3f;
    }
}
#endif
