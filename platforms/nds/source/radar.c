/* SPDX-License-Identifier: MIT */
/* The radar (radar.h). */
#include <math.h>
#include <stdio.h>

#include <nds.h>

#include "../../3ds/datadir.h"
#include "../../3ds/gmap.h"
#include "../../3ds/target.h"
#include "entities.h"
#include "hud.h"
#include "map.h"
#include "radar.h"

/* how far the dots reach, in yalms */
#define RANGE 20.0f
/* the letters and the dots stay inside the rim */
#define LETTER_RX (HUD_DIAL_RX - 6)
#define LETTER_RY (HUD_DIAL_RY - 5)
#define DOT_RX (HUD_DIAL_RX - 3)
#define DOT_RY (HUD_DIAL_RY - 3)
#define MARKS 64

static struct hud_mark marks[MARKS];
static int nmarks;
/* the camera's right and ahead along the ground */
static float right[2], ahead[2];

/*
 * A mark dx, dz yalms or units from the middle, on a dial of half sizes
 * rx, ry that reaches range
 */
static void add(float dx, float dz, float rx, float ry, float range,
		char letter, uint32_t colour)
{
	float across = dx * right[0] + dz * right[1];
	float up = dx * ahead[0] + dz * ahead[1];

	if (nmarks == MARKS)
		return;
	marks[nmarks++] = (struct hud_mark){
		(uint8_t)lroundf(HUD_DIAL_X + across * rx / range),
		(uint8_t)lroundf(HUD_DIAL_Y - up * ry / range), letter, colour
	};
}

/* the jobs that sense monsters, as the game's Wide Scan and Trackers */
static bool sees_monsters(int job)
{
	return job == 6 || job == 9 || job == 11 || job == 13 || job == 15 ||
	       job == 16;
}

static void near_us(const struct xi_zone *z, const float me[3])
{
	bool monsters = sees_monsters(z->stats.job) ||
			sees_monsters(z->stats.sub_job);
	const uint16_t *list;
	int i, k, n = entities_listed(&list);

	for (k = 0; k < n; k++) {
		const struct xi_entity *e = &z->entity[list[k]];
		float dx, dz;
		uint32_t colour;

		i = list[k];
		if (!e->seen || e->hidden || e->kind == XI_NONE ||
		    i == z->self_index)
			continue;
		dx = e->pos[0] - me[0];
		dz = e->pos[2] - me[2];
		if (dx * dx + dz * dz > RANGE * RANGE)
			continue;
		if (target_in_party(z, i))
			colour = 0xC070FFFFu;
		else if (e->is_player)
			colour = 0x50A0FFFFu;
		else if (!e->monster)
			colour = 0x50E050FFu;
		else if (monsters)
			colour = 0xFF4040FFu;
		else
			continue;
		add(dx, dz, DOT_RX, DOT_RY, RANGE, 0, colour);
	}
}

void radar_draw(const struct xi_zone *z, const float me[3], int zone,
		double seconds, int weather)
{
	const struct game_map *m;
	/* a Vana'diel minute is 2.4 Earth seconds */
	uint32_t minutes = (uint32_t)(uint64_t)(seconds / 2.4);
	char time[8], square[16] = "";

	map_ground(right, ahead);
	nmarks = 0;
	add(0, 1, LETTER_RX, LETTER_RY, 1, 'N', 0xFF8080FFu);
	add(1, 0, LETTER_RX, LETTER_RY, 1, 'E', 0xC0C0C0FFu);
	add(-1, 0, LETTER_RX, LETTER_RY, 1, 'W', 0xC0C0C0FFu);
	add(0, -1, LETTER_RX, LETTER_RY, 1, 'S', 0xC0C0C0FFu);
	if (z) {
		near_us(z, me);
	} else {
		add(6, 9, DOT_RX, DOT_RY, RANGE, 0, 0x50E050FFu);
		add(-11, 4, DOT_RX, DOT_RY, RANGE, 0, 0x50A0FFFFu);
		add(3, -8, DOT_RX, DOT_RY, RANGE, 0, 0xC070FFFFu);
		add(12, -5, DOT_RX, DOT_RY, RANGE, 0, 0xFF4040FFu);
	}
	/* us, in the middle */
	add(0, 0, DOT_RX, DOT_RY, RANGE, 0, 0xFFFFFFFFu);
	snprintf(time, sizeof(time), "%02u:%02u",
		 (unsigned int)(minutes % 1440 / 60),
		 (unsigned int)(minutes % 60));
	gmap_load(DATA_FILE("gmap/maps.bin"));
	m = gmap_ours(zone, me);
	if (m)
		gmap_square(m, me, square, sizeof(square));
	hud_radar(marks, nmarks, time, square, weather);
}
