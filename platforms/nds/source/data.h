/* SPDX-License-Identifier: MIT */
#ifndef XINDS_DATA_H
#define XINDS_DATA_H

/*
 * The folder the data files are in: sd:/xinds (or fat:/xinds) when it
 * has a maps folder, else NitroFS, so a small test .nds still plays.
 */
const char *data_dir(void);

#endif
