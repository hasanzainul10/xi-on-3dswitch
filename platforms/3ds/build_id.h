/*
 * The commit a build is made from, and the release tag (3ds-v0.8) it
 * follows, or "". tools/build_3ds.py writes them into build/3ds/build_id.c
 * at each build.
 */
#pragma once

extern const char xi_build_id[];
extern const char xi_release[];
