/* SPDX-License-Identifier: MIT */
/* The list of entity slots in use (entities.h). */
#include <stdbool.h>

#include "entities.h"

#define WORDS (XI_ENTITIES / 32)
/* all the slots in 16 frames */
#define WORDS_A_FRAME (WORDS / 16)

/* a bit for each slot: seen at the last look, and listed */
static uint32_t seen[WORDS], listed[WORDS];
static uint16_t list[XI_ENTITIES];
static int count, next_word;

/* Looks at 32 slots; true when the list changes. */
static bool look(const struct xi_zone *z, int word)
{
	const struct xi_entity *e = &z->entity[word * 32];
	uint32_t now = 0, was = listed[word];
	int i;

	for (i = 0; i < 32; i++)
		now |= (uint32_t)(e[i].seen != 0) << i;
	/* one that left is kept for a round, so that all see it go */
	listed[word] = now | seen[word];
	seen[word] = now;
	return listed[word] != was;
}

static void make_list(void)
{
	int word;

	count = 0;
	for (word = 0; word < WORDS; word++) {
		uint32_t bits = listed[word];

		while (bits) {
			list[count++] = word * 32 + __builtin_ctz(bits);
			bits &= bits - 1;
		}
	}
}

int entities_listed(const uint16_t **out)
{
	*out = list;
	return count;
}

void entities_frame(const struct xi_zone *z)
{
	bool changed = false;
	int i;

	for (i = 0; i < WORDS_A_FRAME; i++) {
		changed |= look(z, next_word);
		next_word = (next_word + 1) % WORDS;
	}
	if (changed)
		make_list();
}

void entities_all(const struct xi_zone *z)
{
	int word;

	for (word = 0; word < WORDS; word++)
		look(z, word);
	make_list();
}

int entity_find(const struct xi_zone *z, uint32_t id)
{
	int i, k;

	for (k = 0; k < count; k++)
		if (z->entity[list[k]].id == id && z->entity[list[k]].seen)
			return list[k];
	/* one too new to be listed */
	for (i = 0; i < XI_ENTITIES; i++)
		if (z->entity[i].id == id && z->entity[i].seen)
			return i;
	return -1;
}
