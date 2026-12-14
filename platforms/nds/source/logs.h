/* SPDX-License-Identifier: MIT */
/*
 * The quest and mission logs (0x056) and the key items (0x055), pages of
 * the menu. They are named from tools/quests3ds.py's logs/ and
 * keyitems.bin.
 */
#ifndef XINDS_LOGS_H
#define XINDS_LOGS_H

#include <stdbool.h>
#include <stdint.h>

struct xi_zone;

enum log_kind {
	LOG_QUESTS,
	LOG_MISSIONS,
	LOG_KEY_ITEMS,
};

void logs_open(struct xi_zone *z, enum log_kind kind);
bool logs_shown(void);
/* also frees what was read from the card */
void logs_close(void);
/* the buttons and a touch; B at the first of its pages closes them */
void logs_input(struct xi_zone *z, uint32_t down, int touch_y);
void logs_draw(struct xi_zone *z);

#endif
