/* SPDX-License-Identifier: MIT */
/*
 * /follow: walk toward one character until the pad is pushed or it goes.
 * As the 3DS's, we stop within FOLLOW_NEAR yalms of it.
 */
#ifndef XINDS_FOLLOW_H
#define XINDS_FOLLOW_H

#include <stdbool.h>

struct xi_zone;

void follow_start(const struct xi_zone *z, int index);
void follow_stop(void);
bool follow_on(void);
/*
 * One step toward the one followed: pos and yaw moved, the yalms gone in
 * the result. dt is in seconds. It lets go if the one followed has.
 */
float follow_step(const struct xi_zone *z, float pos[3], float *yaw, int speed,
		  float dt);

#endif
