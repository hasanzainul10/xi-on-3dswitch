/* SPDX-License-Identifier: MIT */
#ifndef XINDS_ENTITIES_H
#define XINDS_ENTITIES_H

#include <stdint.h>

#include "../../3ds/net/xinet.h"

/*
 * The entity slots in use, in order. The zone has XI_ENTITIES slots and
 * uses a few hundred at most, and a look through them all takes the DS
 * over 4 ms, as each one is read from main memory. A newcomer is listed
 * within a second, and one that left stays for as long, so the
 * caller still checks seen.
 */
int entities_listed(const uint16_t **list);

/* looks at the next part of the slots, once a frame */
void entities_frame(const struct xi_zone *z);

/* looks at all of them, for a new zone */
void entities_all(const struct xi_zone *z);

/* the seen entity with this id, -1 for none */
int entity_find(const struct xi_zone *z, uint32_t id);

#endif
