/* SPDX-License-Identifier: MIT */
/*
 * What we carry and wear: the inventory's items, the 16 equipment
 * slots, and using an item. The 3DS and DS clients share these.
 */
#pragma once

#include <3ds.h>

#include "net/xinet.h"

#define JOB_NAMES 23
extern const char *const g_jobs[JOB_NAMES];
extern const char *const g_slot_name[16];

/* a job's three letters ("WAR"), or "?" */
const char *job_name(u8 job);
/* the inventory's slots that hold an item, the first (gil) left out */
int inventory(const struct xi_zone *z, u8 *slots);
/* whether the item in a bag's slot is worn */
int worn_slot(const struct xi_zone *z, int bag, int slot);
/* what is worn in equipment slot k (as g_slot_name), or NULL */
const struct xi_item *worn_item(const struct xi_zone *z, int k);
/* the inventory's item at slot used on entity t, or on us when t is -1 */
void item_on(struct xi_zone *z, int slot, int t);
