/* SPDX-License-Identifier: MIT */
#include <string.h>

#include "motion.h"

/* each motion's name in the files: a held pose plays its middle part */
static const char names[MOTIONS][4] = {
	"idl", "wlk", "run", "btl", "ded", "cor", "ma1", "si1", "lg0", "lg1",
	"lg2", "at0", "at1", "at2", "rx0", "rx1", "rx2", "fh0", "fh1", "fh3",
	"fh4", "fh5", "fh6", "fh7", "fh9", "fha", "fhb", "fhc", "fhd",
};

/* the emotes' motions: the names tools/gear3ds.py gives, as emote.c picks */
static const char named[][4] = {
	"poi", "bow", "sl1", "sl2", "sl3", "kne", "lau", "wee", "den", "nod",
	"wav", "wel", "gla", "che", "clp", "pok", "sta", "sig", "cmf", "sur",
	"why", "blu", "ang", "ups", "pan", "thk", "fum", "gut", "ye6", "tos",
	"dc0", "dc1", "dc2", "dc3", "def", "dig", "mow", "bel",
	"xe0", "xe1", "xe2", "xe3", "xe4", "xe5", "xe6",
	"ce0", "ce1", "ce2", "ce3", "ce4", "ce5", "ce6",
	"j01", "j02", "j03", "j04", "j05", "j06", "j07", "j08", "j09", "j10",
	"j11", "j12", "j13", "j14", "j15", "j16", "j17", "j18", "j19", "j20",
	"j21", "j22",
};

#define NAMED ((int)(sizeof(named) / sizeof(named[0])))

int motion_named(const char *name)
{
	int i;

	for (i = 0; i < NAMED; i++)
		if (!memcmp(named[i], name, 4))
			return MOTION_NAMED + i;
	return -1;
}

int motion_find(const uint8_t *table, int count, int stride, int motion)
{
	const char *name;
	int i;

	if (motion < 0 || motion >= MOTION_NAMED + NAMED)
		return -1;
	name = motion < MOTIONS ? names[motion] : named[motion - MOTIONS];
	for (i = 0; i < count; i++) {
		if (!memcmp(table + i * stride, name, 4))
			return i;
	}
	return -1;
}
