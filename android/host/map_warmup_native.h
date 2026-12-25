/* The warm-up behind a map load (map_warmup_native.c): what the traversal of the scene (cull_native.c) asks it. */
#ifndef VOID_MAP_WARMUP_NATIVE_H
#define VOID_MAP_WARMUP_NATIVE_H

/* The scene is being drawn for the warm-up: 1 = nothing goes on a list, 2 = the clipper is the ground of all views; always both */
extern int void_map_warmup_on;
int void_map_warmup_ground(float matrix[16], float planes[][4]); /* the ground of all views; the number of planes */
void void_map_warmup_init(void);

#endif
