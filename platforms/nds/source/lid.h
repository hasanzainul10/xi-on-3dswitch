/*
 * The DS lid. A shut lid only darkens the screens: waking from real sleep
 * has crashed a DSi.
 */
#ifndef XI_NDS_LID_H
#define XI_NDS_LID_H

#include <stdbool.h>

/* Call once, before the first lid_watch(). */
void lid_init(void);
/* Follows the lid as of the last scanKeys(). True while it is shut. */
bool lid_watch(void);
/* Returns once the lid is open. */
void lid_wait(void);

#endif
