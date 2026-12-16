/* SPDX-License-Identifier: MIT */
/* The camera (camera.h). */
#include <stdlib.h>
#include <string.h>

#include "camera.h"
#include "map.h"
#include "page.h"
#include "settings.h"

/* half the box the character walks free in, across and up, map pixels */
#define BOX_X 40
#define BOX_Y 28
/* a jump farther than this (a zone change, a warp) is not followed */
#define JUMP 64
/* how long Drift waits still before it eases back, and how fast it does */
#define STILL_S 0.3f
#define BACK_RATE 6.0f
/* how fast Centred catches up, a second */
#define CATCH_RATE 10.0f

static const char *const names[CAMERAS] = { "drift", "stay", "centred" };
static enum camera_mode mode = CAMERAS;
/* the camera's middle, in map pixels, kept as floats to ease smoothly */
static float at_x, at_y, still;
static bool placed;
static bool locked, first;

enum camera_mode camera_mode(void)
{
	const char *name;
	int i;

	if (mode != CAMERAS)
		return mode;
	name = settings_get("camera", names[CAMERA_DRIFT]);
	mode = CAMERA_DRIFT;
	for (i = 0; i < CAMERAS; i++) {
		if (!strcmp(name, names[i]))
			mode = (enum camera_mode)i;
	}
	log_line("camera %s\n", names[mode]);
	return mode;
}

void camera_set_mode(enum camera_mode m)
{
	mode = m < CAMERAS ? m : CAMERA_DRIFT;
	settings_set("camera", names[mode]);
	log_line("camera %s\n", names[mode]);
}

const char *camera_name(enum camera_mode m)
{
	return m < CAMERAS ? names[m] : names[CAMERA_DRIFT];
}

bool camera_follows(void)
{
	return !strcmp(settings_get("follow", "off"), "on");
}

void camera_set_follows(bool on)
{
	settings_set("follow", on ? "on" : "off");
	log_line("follow %s\n", on ? "on" : "off");
}

bool camera_locked(void)
{
	return locked;
}

void camera_set_locked(bool on)
{
	locked = on;
}

bool camera_first(void)
{
	return first;
}

void camera_set_first(bool on)
{
	first = on;
	map_first(on);
}

void camera_snap(int cx, int cy)
{
	at_x = (float)cx;
	at_y = (float)cy;
	still = 0;
	placed = true;
}

/* v moved toward goal by rate of the way a second, dt seconds on. */
static float ease(float v, float goal, float rate, float dt)
{
	float k = rate * dt;

	return v + (goal - v) * (k > 1 ? 1 : k);
}

/* The camera's middle moved as little as keeps c within half a box. */
static float push(float at, int c, int half)
{
	if (c > at + half)
		return (float)(c - half);
	if (c < at - half)
		return (float)(c + half);
	return at;
}

void camera_follow(int cx, int cy, bool moving, float dt, int *x, int *y)
{
	if (!placed || abs(cx - (int)at_x) > JUMP + BOX_X ||
	    abs(cy - (int)at_y) > JUMP + BOX_Y)
		camera_snap(cx, cy);
	still = moving ? 0 : still + dt;
	switch (camera_mode()) {
	case CAMERA_CENTRED:
		at_x = ease(at_x, (float)cx, CATCH_RATE, dt);
		at_y = ease(at_y, (float)cy, CATCH_RATE, dt);
		break;
	case CAMERA_DRIFT:
		if (still >= STILL_S) {
			at_x = ease(at_x, (float)cx, BACK_RATE, dt);
			at_y = ease(at_y, (float)cy, BACK_RATE, dt);
		}
		/* fall through: the box holds while it walks */
	default:
		at_x = push(at_x, cx, BOX_X);
		at_y = push(at_y, cy, BOX_Y);
		break;
	}
	*x = (int)(at_x + 0.5f);
	*y = (int)(at_y + 0.5f);
}
