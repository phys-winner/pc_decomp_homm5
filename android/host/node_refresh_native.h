/* node_refresh_native.c for cull_native.c: the guest stack below its frame and what its bookkeeping counts. */
#ifndef VOID_NODE_REFRESH_NATIVE_H
#define VOID_NODE_REFRESH_NATIVE_H
#include <stdint.h>
struct void_trail;
typedef struct void_node_refresh_state {
    uint32_t sp;                                    /* where guest calls push */
    uint32_t calls, edges;                          /* guest calls and backward branches of the original */
    uint32_t root, home;                            /* the octree's root and the scene's list owner */
    int on;                                         /* void_node_refresh_native() */
    struct void_trail *trail;
} void_node_refresh_state;
int void_node_refresh_native(void);                 /* 0: the file node-refresh-original, the lifted bodies run */
extern int void_node_refresh_on;
struct void_trail *void_node_refresh_trail(uint32_t home, uint32_t frame);   /* NULL: the trails are off */
void void_node_refresh(void_node_refresh_state *n, uint32_t lists, uint32_t frame);
#endif
