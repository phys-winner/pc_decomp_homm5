/* Seeded, bounded synthetic worlds. No oracle code or native implementation
 * is used to calculate expectations. Every case is executed by both VMs. */
static uint32_t fuzz_rng=0x4C8CB049u;
static uint32_t fuzz_next(void) {
    uint32_t x=fuzz_rng;
    x^=x<<13; x^=x>>17; x^=x<<5;
    return fuzz_rng=x;
}
static uint32_t fuzz_field(unsigned iteration, uint32_t max) {
    const uint32_t edges[]={0,1,2,3,0xFF,0x100,0x1FF,0xFFFF,0x1FFFF,0x1FFFFFF,0x2000000,0x3FFFFFF};
    return iteration<sizeof edges/sizeof edges[0] ? edges[iteration]&max : fuzz_next()&max;
}
static double fuzz_number(void) {
    return (double)(int32_t)fuzz_next()/4096.0;
}
static void fuzz_object(uint32_t address) {
    MEM32(address)=1+fuzz_next()%5;
    MEM32(address+4)=fuzz_next();
    double v=fuzz_number();
    memcpy((void *)ADDR(address+8),&v,8);
    if(MEM32(address)!=2) MEM32(address+8)=1+fuzz_next()%15;
}

static void test_randomized(void) {
    const char *setting=getenv("HOMM5_LUA_FUZZ_ITERATIONS");
    char *end=NULL;
    unsigned long iterations=setting?strtoul(setting,&end,10):64;
    if(setting && (!*setting || *end || iterations<16 || iterations>100000)) {
        fprintf(stderr,"HOMM5_LUA_FUZZ_ITERATIONS must be 16..100000 per opcode/edition\n");
        g_fail++; return;
    }
    printf("FUZZ seed=4C8CB049 iterations=%lu editions=3 opcodes=49\n",iterations);
    g_fuzz=1;
    for(int ed=0;ed<3;ed++) for(int op=0;op<49;op++) {
        int before=g_pass;
        for(unsigned it=0;it<iterations;it++) {
            uint32_t seed=fuzz_rng, u=fuzz_field(it,0x3FFFFFFu);
            uint32_t a=fuzz_field(it,0x1FFFFu), b=fuzz_field(it,0x1FFu);
            uint32_t base=fuzz_next()%8, top=32, pc=16, stack=STACK;
            uint32_t instruction=op|(fuzz_next()&0xFFFFFFC0u);
            int s=(int)(fuzz_next()%15)-7;
            if(it<4) s=(int[]){0,1,-2,-15}[it];
            if(s==-1) s=-2; /* a taken branch must not repeat a stack pop */
            switch(op) {
            case 1: case 6: case 7: case 8: case 9: case 10: case 12:
            case 14: case 16: case 17: case 19: case 24:
                instruction=INS(op,u,0); break;
            case 2: case 3: case 20: case 21: case 48:
                instruction=INS(op,b,a); break;
            case 4: case 5: case 22: case 29:
                /* Count fields are bounded by the allocated stack window. */
                u=fuzz_field(it,0x1FFu);
                instruction=INS(op,u,0); break;
            case 11: case 15: case 18:
                u=it<2?it:fuzz_next()%24;
                instruction=INS(op,u,0); break;
            }
            if(op>=32 && op<=42 || op>=44 && op<=47) instruction=JMPINS(op,s);
            if(op==4) top=16;
            if(op==5) top=u+32;
            if(op==1) {
                u=fuzz_field(it,0x1FFu);
                instruction=INS(op,u,0); top=base+u+16;
            }
            if(op==2 || op==3) {
                top=base+(a>b?a:b)+32;
                if(top>4090) stack=0xB00000;
            }
            if(op==20) {
                /* Keep even A=131071 a valid table/key/value layout. */
                if(a<3) a=3;
                top=a+b+4;
                instruction=INS(op,b,a);
                if(top>4090) stack=0xB00000;
            }
            if(op==21) top=b+16;
            if(op==22) top=u*2+16;
            if(op==29) top=u+16;
            if(op==48) top=b+16;
            build_world(ed,instruction,(int)top);
            MEM32(ST+0x14)=stack;
            MEM32(FRAME+8)=base;
            MEM32(FRAME)=fuzz_next()%8;
            MEM32(PTAB+MEM32(FRAME)*8+4)=PROTO;
            MEM32(FRAME+4)=fuzz_next()%8;
            MEM32(CLOS+MEM32(FRAME+4)*8+4)=CLOS+0x100;
            MEM32(CLOS+0x10C)=UPS;
            MEM32(FRAME+12)=pc;
            MEM32(CODE)=0;
            MEM32(CODE+pc*4)=instruction;
            /* Branch targets and fallthrough have distinguishable saved PCs.
             * Negative branches land in separate ENDs, never in the test op. */
            for(unsigned i=0;i<64;i++) if(i!=pc) MEM32(CODE+i*4)=0;
            unsigned init=top+16;
            for(unsigned i=0;i<init;i++) fuzz_object(stack+i*16);
            for(unsigned i=0;i<16;i++) fuzz_object(UPS+i*16);
            for(unsigned i=0;i<8;i++) fuzz_object(RES+i*16);
            g_result_slot=fuzz_next()%8;
            if(op==20) {
                puttag((int)(top-a),4,1);
                fuzz_object(stack+(top-a+1)*16);
                fuzz_object(stack+(top-1)*16);
            }
            if(op==21) puttag((int)(top-b-1),4,1);
            if(op==22) puttag((int)(top-2*u-1),4,1);
            /* Full 26-bit indices use relocated array bases, with every
             * effective access in an allocated constant/upvalue window.
             * This deliberately checks guest32 unsigned address arithmetic. */
            if(op==7 || op==12 || op==14 || op==16 || op==19) {
                MEM32(PROTO+0x48)=KSTR-u*4;
                MEM32(KSTR)=0x580000+fuzz_next()%1024;
            }
            if(op==8 || op==9) {
                double v=fuzz_number();
                MEM32(PROTO+4)=KNUM-u*8;
                memcpy((void *)ADDR(KNUM),&v,8);
            }
            if(op==10) MEM32(CLOS+0x10C)=UPS-u*16;
            if(op==48) {
                MEM32(PROTO+0x10)=KPROT-a*4;
                MEM32(KPROT)=PROTO+0x100;
            }
            if(op==13 || op==14 || op==15 || op==16) {
                g_realloc=it%2;
                puttag((int)(top-(op==13?2:1)),4,1);
            }
            if(op==23 || op==25 || op==26 || op==27 || op==24 || op==30) {
                int unary=op==24 || op==30;
                if(it%4==0) puttag((int)(top-1),3,1);
                else putd((int)(top-1),fuzz_number());
                if(!unary) {
                    if(it%4==1) puttag((int)(top-2),3,2);
                    else putd((int)(top-2),fuzz_number());
                }
                g_tonum_rewrite=it%3==0; g_tonum_value=fuzz_number();
            }
            if(op==28) g_pow_eax=it%2;
            if(op==32 || op==33) {
                if(it%2) memcpy((void *)ADDR(stack+(top-1)*16),(void *)ADDR(stack+(top-2)*16),16);
            }
            if(op>=34 && op<=37) {
                putd((int)(top-2),it%2?1:3); putd((int)(top-1),2);
            }
            if((op>=38 && op<=41) || op==31) puttag((int)(top-1),it%2?1:2,1);
            if(op==44 || op==45) {
                putd((int)(top-3),(int32_t)(fuzz_next()%15)-7);
                putd((int)(top-2),(int32_t)(fuzz_next()%15)-7);
                putd((int)(top-1),it%2?-1:1);
                if(it%4==0) {
                    puttag((int)(top-3+it%3),3,1);
                    g_tonum_rewrite=it%8==0; g_tonum_value=fuzz_number();
                }
            }
            if(op==46 || op==47) {
                puttag((int)(top-(op==46?1:3)),4,1);
                if(op==47) puttag((int)(top-2),1+it%3,1);
                g_lfor_mode=it%4;
            }
            if(op==2 || op==3) {
                /* Spy models call effects; guest function slots remain valid. */
                uint32_t slot=base+a;
                puttag((int)slot,5,1);
                g_helper_delta=it%3;
                g_reenter=op==2 && it%4==0;
            }
            if(op==20 || op==29) g_helper_delta=it%3;
            g_helper_fail=it%5==0;
            const uint16_t cw[]={0x007F,0x027F,0x037F,0x0C7F};
            fp_set_cw(cw[fuzz_next()%4]);
            char name[128];
            snprintf(name,sizeof name,"fuzz-seed%08X-i%u-word%08X",seed,it,instruction);
            run_pair(name,ed,op);
            if(g_fail) {g_fuzz=0; return;}
        }
        printf("FUZZ ed=%d op=%d cases=%d\n",ed,op,g_pass-before);
    }
    g_fuzz=0;
    printf("FUZZ complete cases=%lu seed=4C8CB049\n",iterations*3*49);
}
