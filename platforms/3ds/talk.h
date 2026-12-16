/* SPDX-License-Identifier: MIT */
/*
 * Talking to NPCs: an event the server begins, run by event.c's script,
 * with the server's numbers and answers fed in and the script's replies
 * sent back, and the lines NPCs say outside events (0x02A, 0x027). The
 * 3DS and DS clients share these; each shows the lines and choices.
 */
#pragma once

#include <stddef.h>

#include <3ds.h>

#include "net/xinet.h"

/*
 * The zone's event (z->event) begun, as us named name of race (1 to
 * 8). 0 when there is no script for it.
 */
int talk_start(struct xi_zone *z, const char *name, int race);
/*
 * Each frame of an event: the server's news in, the script run, its
 * replies out, and each line it shows said in the log (chat_line()).
 * 1 when the event's end went to the server.
 */
int talk_run(struct xi_zone *z);
/* called with each line talk_run says; the default does nothing */
void talk_said(const char *line);
/* choice k of the choices shown, without its leading spaces */
void talk_choice(int k, char *out, size_t size);
/*
 * An NPC's line outside an event, as text, and who said it ("" when
 * the line names no one)
 */
void talk_line(const struct xi_talk *t, char *by, size_t by_size,
	       char *text, size_t size);
