#include "core_fight.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned mask(core_cpu *c, size_t n) {
    unsigned char out[16]; unsigned m = 0;
    size_t count = core_pool_select(c, n, out), found = 0;
    for (size_t i = 0; i < n; ++i) if (out[i]) { m |= 1u << i; ++found; }
    assert(count == found); return m;
}
int main(void) {
    /* Dimensity 8300: four A510, three A715, one faster A715. */
    core_cpu poco[8] = {
        {400,2200000,2200000,1},{400,2200000,2200000,1},
        {400,2200000,2200000,1},{400,2200000,2200000,1},
        {950,3200000,3200000,1},{950,3200000,3200000,1},
        {950,3200000,3200000,1},{1024,3350000,3350000,1}};
    assert(mask(poco,8) == 0xf0);
    poco[7].scaling_max_freq = 633000;
    assert(mask(poco,8) == 0x70);
    poco[5].online = 0; assert(mask(poco,8) == 0x50);
    poco[7].scaling_max_freq = 2240000; assert(mask(poco,8) == 0xd0); /* exact 70% */
    poco[7].scaling_max_freq--; assert(mask(poco,8) == 0x50);
    poco[7].scaling_max_freq = -1; assert(mask(poco,8) == 0xd0);
    /* RMX3851 / Snapdragon 8s Gen3-like: A520, A720, X4. */
    core_cpu rmx[8] = {{300,2000000,2000000,1},{300,2000000,2000000,1},
        {300,2000000,2000000,1},{780,2800000,2800000,1},
        {780,2800000,2800000,1},{780,2800000,2800000,1},
        {780,2800000,2800000,1},{1024,3000000,3000000,1}};
    assert(mask(rmx,8) == 0xf8);
    rmx[7].scaling_max_freq = 633000; assert(mask(rmx,8) == 0x78);
    core_cpu pixel[8] = {{350,1800000,1800000,1},{350,1800000,1800000,1},
        {350,1800000,1800000,1},{350,1800000,1800000,1},
        {700,2250000,2250000,1},{700,2250000,2250000,1},
        {1024,2800000,2800000,1},{1024,2800000,2800000,1}};
    assert(mask(pixel,8) == 0xf0);
    for (int i=0;i<8;i++) pixel[i].capacity=-1;
    assert(mask(pixel,8) == 0xf0); /* missing capacity: hardware max kind */
    for (int i=4;i<8;i++) pixel[i].online=0;
    assert(mask(pixel,8) == 0); /* never select slow cores to fill an empty pool */
    core_cpu same[2]={{500,2000000,2000000,1},{500,2000000,2000000,0}};
    assert(mask(same,2) == 1); assert(mask(same,0) == 0);
    core_cpu partial[4]={{300,3000000,3000000,1},{900,3000000,3000000,1},
        {-1,3000000,3000000,1},{1024,3000000,3000000,1}};
    assert(mask(partial,4)==10); /* one missing capacity never admits slow/unknown */
    partial[0].online=0;assert(mask(partial,4)==10);
    core_fight w={0};
    for (unsigned i=0;i<29;i++) assert(!core_fight_note(&w,i*UINT64_C(100000000)));
    assert(core_fight_note(&w,UINT64_C(2900000000)));
    assert(core_fight_note(&w,UINT64_C(999000000000))); /* sticky */
    memset(&w,0,sizeof w);
    for(unsigned i=0;i<30;i++) assert(!core_fight_note(&w,i*UINT64_C(1000000000)));
    for(unsigned i=0;i<29;i++) core_fight_note(&w,UINT64_C(30000000000)+i);
    assert(w.sticky); /* sliding window recovers after old events expire */
    memset(&w,0,sizeof w);
    for(unsigned i=0;i<29;i++) assert(!core_fight_note(&w,0));
    assert(core_fight_note(&w,CORE_FIGHT_WINDOW_NS)); /* inclusive boundary */
    memset(&w,0,sizeof w);
    for(unsigned i=0;i<29;i++) assert(!core_fight_note(&w,0));
    assert(!core_fight_note(&w,CORE_FIGHT_WINDOW_NS+1));
    int forced=-1;
    assert(!core_fight_mode(NULL,NULL,NULL,&forced) && !forced);     /* no launcher option: off */
    assert(!core_fight_mode("off",NULL,NULL,&forced) && !forced);
    assert(core_fight_mode("auto",NULL,NULL,&forced) && !forced);    /* HyperOS default */
    assert(core_fight_mode("pool",NULL,NULL,&forced) && forced);
    assert(core_fight_mode("off",NULL,"1",&forced) && forced);       /* QA force without the option */
    assert(!core_fight_mode("pool","0","1",&forced) && !forced);     /* disable overrides force */
    assert(core_fight_mode("off","1",NULL,&forced) && !forced);      /* QA enable */
    assert(core_fight_mode("pool",NULL,"0",&forced) && !forced);     /* QA keeps detection, no force */
    assert(core_fight_mode("off","",NULL,&forced)==0);               /* empty QA value = unset */
    puts("PASS core fight: layouts, throttle, offline, clock fallback, boundary, sliding window, sticky, option mode");
    return 0;
}
