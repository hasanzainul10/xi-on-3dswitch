/* SPDX-License-Identifier: MIT */
#include "revive.h"

int g_res_prompt;

int revive_dead(const struct xi_zone *z)
{
	return z->status == 2 || z->status == 3;
}

int revive_poll(const struct xi_zone *z)
{
	static u32 seen;

	if (g_res_prompt && !revive_dead(z)) {
		g_res_prompt = 0;
		return 1;
	}
	if (z->res_offers == seen)
		return 0;
	seen = z->res_offers;
	if (!revive_dead(z) || (z->res_type != 1 && z->res_type != 2))
		return 0;
	g_res_prompt = z->res_type;
	return 1;
}

void revive_answer(struct xi_zone *z, int yes)
{
	/* 0 accepts, 1 declines (0x01A's RaiseMenu, TractorMenu) */
	xi_zone_use(z, z->login->character, z->self_index,
		    g_res_prompt == 1 ? XI_RAISE : XI_TRACTOR, yes ? 0 : 1);
	g_res_prompt = 0;
}

void revive_home(struct xi_zone *z)
{
	xi_zone_act(z, z->login->character, z->self_index, XI_HOME_POINT);
}
