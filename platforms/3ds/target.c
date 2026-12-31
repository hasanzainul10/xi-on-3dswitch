/* SPDX-License-Identifier: MIT */
#include <math.h>

#include "page.h"
#include "target.h"

int g_target = -1, g_engaged;
u32 g_fought;

int target_ok(const struct xi_zone *z, int i)
{
	const struct xi_entity *e = &z->entity[i];

	return e->seen && !e->hidden && i != z->self_index &&
	       (e->is_player || e->kind != XI_NONE) && e->status != 2 &&
	       e->status != 3;
}

int target_is_monster(const struct xi_zone *z, int i)
{
	return i >= 0 && z->entity[i].monster;
}

int target_in_party(const struct xi_zone *z, int i)
{
	if (i == z->self_index)
		return 1;
	for (int k = 0; k < z->nmembers; ++k)
		if (z->member[k].index == i &&
		    z->entity[i].id == z->member[k].id && z->entity[i].seen)
			return 1;
	return 0;
}

float target_distance(const struct xi_zone *z, const float me[3], int i)
{
	const float *p = z->entity[i].pos;
	float dx = p[0] - me[0], dz = p[2] - me[2];

	return sqrtf(dx * dx + dz * dz);
}

int target_claimed(const struct xi_zone *z, const struct xi_entity *e)
{
	if (!e->claim)
		return 0;
	if (z->login && e->claim == z->login->character)
		return 1;
	for (int k = 0; k < z->nmembers; ++k)
		if (z->member[k].id == e->claim)
			return 1;
	return 0;
}

u32 target_colour(const struct xi_zone *z, const struct xi_entity *e)
{
	if (e->is_player)
		return TAG_PLAYER;
	if (!e->monster)
		return TAG_NPC;
	return !e->claim		? TAG_MONSTER :
	       target_claimed(z, e) ? TAG_OURS :
				      TAG_THEIRS;
}

/* 1 when entity i is within about 60 degrees of yaw's way */
static int ahead(const struct xi_zone *z, const float me[3], float yaw,
		 int i)
{
	const float *p = z->entity[i].pos;
	float dx = p[0] - me[0], dz = p[2] - me[2];
	float d = sqrtf(dx * dx + dz * dz);

	return d < 1.0f || (dx * sinf(yaw) + dz * cosf(yaw)) > 0.5f * d;
}

void target_step(const struct xi_zone *z, const float me[3], float yaw,
		 int dir)
{
	float now = g_target >= 0 ? target_distance(z, me, g_target) : -1.0f;
	float best = 0.0f, end = 0.0f, front = 0.0f;
	int pick = -1, first = -1, seen = -1;

	for (int i = 0; i < XI_ENTITIES; ++i) {
		float d;

		if (i == g_target || !target_ok(z, i) || target_in_party(z, i))
			continue;
		d = target_distance(z, me, i);
		if (d > TARGET_REACH)
			continue;
		if (g_target < 0 && ahead(z, me, yaw, i) &&
		    (seen < 0 || d < front)) {
			front = d;
			seen = i;
		}
		/* the end it starts again from: the nearest, or the farthest */
		if (first < 0 || (dir > 0 ? d < end : d > end)) {
			end = d;
			first = i;
		}
		if ((dir > 0 ? d >= now : d <= now) &&
		    (pick < 0 || (dir > 0 ? d < best : d > best))) {
			best = d;
			pick = i;
		}
	}
	if (g_target < 0 || pick < 0)
		pick = seen >= 0 ? seen : first;
	if (pick >= 0)
		g_target = pick;
}

int target_side(const struct xi_zone *z, const float me[3], int dir,
		int (*where)(const struct xi_zone *z, int i, int *x))
{
	int now = 0, best = 0, end = 0, pick = -1, first = -1;
	int from = g_target >= 0 && where(z, g_target, &now);

	/* places across the screen, two at the same one by their index */
	now = (now * XI_ENTITIES + g_target) * dir;
	for (int i = 0; i < XI_ENTITIES; ++i) {
		int x;

		if (i == g_target || !target_ok(z, i) ||
		    target_in_party(z, i) ||
		    target_distance(z, me, i) > TARGET_REACH ||
		    !where(z, i, &x))
			continue;
		x = (x * XI_ENTITIES + i) * dir;
		if (first < 0 || x < end) {
			end = x;
			first = i;
		}
		if (from && x > now && (pick < 0 || x < best)) {
			best = x;
			pick = i;
		}
	}
	if (pick < 0)
		pick = first;
	if (pick < 0)
		return 0;
	g_target = pick;
	return 1;
}

void target_party_step(const struct xi_zone *z, int dir)
{
	int list[XI_MEMBERS + 1], n = 0, at = -1;

	if (z->self_index < XI_ENTITIES)
		list[n++] = z->self_index;
	for (int i = 0; i < z->nmembers; ++i) {
		const struct xi_member *p = &z->member[i];

		if (p->id != z->login->character && p->index < XI_ENTITIES &&
		    (p->zone == z->zone || p->id >= TRUST_FIRST) &&
		    z->entity[p->index].seen &&
		    z->entity[p->index].id == p->id)
			list[n++] = p->index;
	}
	if (!n)
		return;
	for (int k = 0; k < n; ++k)
		if (list[k] == g_target)
			at = k;
	at = at < 0 ? 0 : (at + dir + n) % n;
	g_target = list[at];
}

void target_fight(struct xi_zone *z, const float me[3], float yaw, int on)
{
	if (on && g_target < 0)
		target_step(z, me, yaw, 1);
	if (on && g_target >= 0)
		xi_zone_act(z, z->entity[g_target].id, (u16)g_target,
			    XI_ATTACK);
	else if (!on)
		xi_zone_act(z, z->login->character, z->self_index,
			    XI_DISENGAGE);
	g_engaged = on && g_target >= 0;
	g_fought = g_engaged ? z->entity[g_target].id : 0;
	log_line("%s %d\n", g_engaged ? "attack" : "disengage", g_target);
}
