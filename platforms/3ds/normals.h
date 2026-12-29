/* The normals of a character's piece, for the light on it (normals.c). */
#ifndef XI_3DS_NORMALS_H
#define XI_3DS_NORMALS_H

#include <stdint.h>

/* a run of vertices that share their bones, in one version of a piece */
struct normal_group {
	uint8_t *verts;
	uint32_t nverts;
	const uint8_t *slots; /* the bone in each of its slots */
};

/* a run of the whole version's triangles, and the group they index */
struct normal_run {
	const uint16_t *index;
	uint32_t count, group;
};

/*
 * Writes each vertex's normal into its last two bytes. The first
 * nwhole groups are the whole version, whose triangles the runs are. The
 * rest are the simplified ones, whose vertices are all among the whole
 * version's. rest is each bone's place with the skeleton at rest, 3 rows
 * of 4. 0 when there is no memory for it.
 */
int piece_normals(const struct normal_group *group, uint32_t ngroups,
		  uint32_t nwhole, const struct normal_run *run, uint32_t nruns,
		  const float *rest, uint32_t nbones);

#endif
