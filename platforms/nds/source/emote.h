/* SPDX-License-Identifier: MIT */
#ifndef XINDS_EMOTE_H
#define XINDS_EMOTE_H

#include "../../3ds/net/xinet.h"

/*
 * The motion (motion.h) an emote plays on one whose status is status,
 * or -1 for none. The numbers and names are those of platforms/3ds/
 * emote.c, which is the client's own table.
 */
int emote_motion(const struct xi_emote *m, int status);

#endif
