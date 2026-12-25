/* Host-local call interface; these fields are the 0x17 guest call mask. */
#ifndef VOID_SKIN_MATH_NATIVE_H
#define VOID_SKIN_MATH_NATIVE_H
#include <stdint.h>
typedef struct skin_math_regs { uint32_t a,c,d,sp; } skin_math_regs;
int void_skin_math_mesh(unsigned bones,skin_math_regs *regs,uint64_t mm[8]);
typedef struct skin_mesh_regs { skin_math_regs call;uint32_t b,bp,si,di; } skin_mesh_regs;
int void_skin_math_batch(skin_mesh_regs *regs,uint32_t scratch);
#endif
