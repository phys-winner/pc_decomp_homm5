/* Omit OS declarations; compile the unchanged production VM translation unit. */
#include "mini_recomp.h"
#include <stdio.h>
#include <stdlib.h>
#define VOID_HOST_H
#define RECOMP_RETADDR 0xDEAD0000u
typedef void (*recomp_func_t)(void);
recomp_func_t void_resolve(uint32_t);
const char *void_data_dir(void);
void void_log(const char *, ...);
