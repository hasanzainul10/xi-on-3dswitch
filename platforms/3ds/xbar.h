/* SPDX-License-Identifier: MIT */
/*
 * The cross bar's slots (hotbar.h) as commands: each slot's name,
 * whether it may be used now, and using it. The 3DS and DS clients share
 * these; each has its own buttons and drawing, and the 3DS runs macros.
 */
#pragma once

#include <3ds.h>

#include "hotbar.h"
#include "names.h"
#include "net/xinet.h"

/* a slot's name: the spell's, the ability's, the item's or the macro's */
const char *xbar_name(const struct hotbar *h, const struct hb_slot *s);
/*
 * Whether a slot may be used now, as the lists grey theirs: known, off
 * its recast, with the MP or TP for it. *wait is the recast's ms left.
 */
int xbar_ready(const struct xi_zone *z, const struct hotbar *h,
	       const struct hb_slot *s, u32 *wait);
/* the first inventory slot that holds item id, or -1 */
int xbar_item(const struct xi_zone *z, u16 id);

enum { XBAR_USED, XBAR_EMPTY, XBAR_NO_ITEM, XBAR_MACRO };
/*
 * A slot's command on entity t, or on us. An item goes on us, unless t
 * is one of our party. A macro is left to the client (XBAR_MACRO).
 */
int xbar_use(struct xi_zone *z, const struct hb_slot *s, int t, int on_us);

/* among the ids we know (bits), the one named name in any case; or -1 */
int known_named(const u8 *bits, int nbits, const struct names *t,
		u16 names_at, const char *name);
/* the first inventory slot of the item named name, or -1 */
int item_named(const struct xi_zone *z, const char *name);
