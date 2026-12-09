/*
 * Where the characters the server moves are drawn, between its updates
 * (walk.c), and the walk or run that matches how fast they go.
 */
#pragma once

#include <3ds.h>

/* Entity i is drawn at x, z from now, its moves before forgotten */
void walk_reset(int i, float x, float z);
/*
 * Entity i's place to draw now (at[0] x, at[1] z) as the server last put
 * it at x, z, and how fast it goes there (units a second). 1 while it
 * moves. A place more than a jump away is taken at once.
 */
int walk_step(int i, float x, float z, u64 now_ms, float at[2], float *pace);
/*
 * Whether going pace units a second is a walk (1) or a run (0), and the
 * rate its motion plays at so the feet keep up: base is the entity's
 * motion speed base (0x00D's, units a second times 10)
 */
int walk_walks(float pace, u8 base, float *rate);
