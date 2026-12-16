/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>

#include "emote.h"
#include "motion.h"

/* job emotes are 74 to 95, one for each job after WAR's 74 */
#define JOB_EMOTE 74
#define JOBS 22
#define SITTING 47
/* the statuses of sitting in a chair */
#define CHAIR_FIRST 63
#define CHAIR_LAST 83
#define SALUTE 2

/*
 * Each emote's motion by name. The client plays nothing for /smile and a
 * few more, as faces are not drawn there; a small motion stands in so
 * that others see something.
 */
static const struct {
	uint8_t number;
	char name[4];
} motions[] = {
	{ 0, "poi" },  { 1, "bow" },  { 2, "sl1" },  { 3, "kne" },
	{ 4, "lau" },  { 5, "wee" },  { 6, "den" },  { 7, "nod" },
	{ 8, "wav" },  { 9, "wav" },  { 10, "wel" }, { 11, "gla" },
	{ 12, "che" }, { 13, "clp" }, { 14, "clp" }, { 15, "nod" },
	{ 16, "pok" }, { 17, "pok" }, { 18, "sta" }, { 19, "sig" },
	{ 20, "cmf" }, { 21, "sur" }, { 22, "why" }, { 23, "why" },
	{ 24, "blu" }, { 25, "ang" }, { 26, "ups" }, { 27, "sig" },
	{ 28, "nod" }, { 29, "pan" }, { 30, "nod" }, { 31, "dc0" },
	{ 32, "thk" }, { 33, "fum" }, { 34, "pok" }, { 35, "sig" },
	{ 36, "gut" }, { 37, "why" }, { 38, "sur" }, { 40, "def" },
	{ 41, "dig" }, { 42, "mow" }, { 43, "ye6" }, { 44, "tos" },
	{ 65, "dc0" }, { 66, "dc1" }, { 67, "dc2" }, { 68, "dc3" },
	{ 73, "bel" },
};

/* the emotes played seated, and the digit of each one's motion */
static const struct {
	uint8_t number;
	char digit;
} seated[] = {
	{ 4, '2' }, { 5, '3' }, { 6, '1' },  { 7, '0' },
	{ 8, '5' }, { 9, '5' }, { 13, '6' }, { 37, '4' },
};

static int named(const char *name)
{
	char key[4] = { name[0], name[1], name[2], 0 };

	return motion_named(key);
}

int emote_motion(const struct xi_emote *m, int status)
{
	char name[4];
	size_t i;

	/* mode 1 is the text alone */
	if (m->mode == 1)
		return -1;
	if (status == SITTING ||
	    (status >= CHAIR_FIRST && status <= CHAIR_LAST)) {
		for (i = 0; i < sizeof(seated) / sizeof(seated[0]); i++) {
			if (seated[i].number != m->emote)
				continue;
			snprintf(name, sizeof(name), "%ce%c",
				 status == SITTING ? 'x' : 'c', seated[i].digit);
			return named(name);
		}
		return -1;
	}
	/* the parameter is the job less 1 */
	if (m->emote >= JOB_EMOTE && m->emote < JOB_EMOTE + JOBS) {
		snprintf(name, sizeof(name), "j%02d", (m->param + 1) % 100);
		return m->param < JOBS ? named(name) : -1;
	}
	for (i = 0; i < sizeof(motions) / sizeof(motions[0]); i++) {
		if (motions[i].number != m->emote)
			continue;
		memcpy(name, motions[i].name, sizeof(name));
		/* a salute is the nation's: San d'Oria, Bastok, Windurst */
		if (m->emote == SALUTE && m->param <= 2)
			name[2] = (char)('1' + m->param);
		return named(name);
	}
	return -1;
}
