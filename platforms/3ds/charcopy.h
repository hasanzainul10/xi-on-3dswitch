/*
 * Copying a character from another server onto the offline card.
 *
 * Signed in to another server, the Status menu's "Copy for offline"
 * saves what that server sent about our character as a snapshot in
 * CHARCOPY_DIR. The file has the layout of the charcapture add-on's
 * /capture, so a snapshot made on a PC can go in the same folder, and
 * the Forever Offline kit's char_import.py takes ours.
 *
 * Before the offline world starts, its server page puts a snapshot onto
 * one of the card's characters, either replacing what it has or merging
 * the two, or makes a new character for it on the same account. The
 * rules are char_import.py's: the server's level cap, no jobs after
 * Treasures of Aht Urhgan, and only items the server knows.
 */
#pragma once

#include <stddef.h>

#include "net/xinet.h"

#define CHARCOPY_DIR "sdmc:/3ds/xi-characters"
#define CHARCOPY_NAMES 16

enum { CHARCOPY_REPLACE, CHARCOPY_MERGE, CHARCOPY_NEW };

/*
 * Saves our character as CHARCOPY_DIR/<name>.json. 1 when saved; why
 * says where, or what went wrong.
 */
int charcopy_save(const struct xi_zone *z, char *why, size_t n);

/* the snapshots in CHARCOPY_DIR, their names without .json; how many */
int charcopy_list(char names[][20], int most);

/*
 * Puts snapshot name onto the card's character charid, as mode says, in
 * one transaction, after a copy of the database is kept in
 * CHARCOPY_DIR/backup.sqlite. CHARCOPY_NEW makes a character on
 * charid's account instead, named as in the snapshot. Only before the
 * servers start. Returns the id of the character written, or 0; report
 * says what came and what was left out.
 */
int charcopy_import(const char *name, int charid, int mode, char *report,
		    size_t n);
