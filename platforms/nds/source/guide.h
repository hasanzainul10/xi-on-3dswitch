/* SPDX-License-Identifier: MIT */
/*
 * Chronicle's guide to a quest or mission, as plain text for a page:
 * who starts it, where, its reward and its steps, or its walkthrough.
 * Reads chronicle.bin, chronicle_pages.bin and chronicle_short.bin on
 * the card.
 */
#ifndef XINDS_GUIDE_H
#define XINDS_GUIDE_H

#include <stdbool.h>

/*
 * The guide of the quest or mission named name, malloc'd. NULL when the
 * files are not on the card or hold no such entry.
 */
char *guide_text(bool quest, const char *name);
/* Lets go of what guide_text() read from the card. */
void guide_close(void);

#endif
