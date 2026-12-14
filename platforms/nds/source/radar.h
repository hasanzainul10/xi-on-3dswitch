/* SPDX-License-Identifier: MIT */
/*
 * The radar at the top screen's left, as the 3DS client's: a dial with
 * north turning with the camera, dots for who is near, and under it
 * Vana'diel's time and our square on the zone's map.
 */
#ifndef XINDS_RADAR_H
#define XINDS_RADAR_H

struct xi_zone;

/*
 * Onto the HUD (hud_radar()), round our place me in zone. seconds is
 * Earth seconds from Vana'diel's epoch. z NULL draws made-up dots, for
 * the offline viewer.
 */
void radar_draw(const struct xi_zone *z, const float me[3], int zone,
		double seconds);

#endif
