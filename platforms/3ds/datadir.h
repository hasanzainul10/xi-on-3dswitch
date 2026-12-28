/*
 * Where the client's data files are. The main set is in DATA_DIR. A data
 * set made from another game build keeps only the files that differ from
 * the main set, in DATA_DIR/sets/<name>/, listed in its files.txt
 * (tools/setup_3ds.py --set). A sign-in profile names the set it plays
 * with, so one card serves servers that want different game builds.
 *
 * The player's own files (profiles, sign-ins, settings, notes, photos,
 * logs) stay in DATA_DIR whatever the set.
 */
#pragma once

#include <stddef.h>

#ifndef DATA_DIR
#define DATA_DIR "sdmc:/3ds/xinet"
#endif
#define DATA_PATH 192

/*
 * Plays with set name ("" for the main set alone). 1 when its files.txt
 * was read or name is empty; 0 keeps the set there was. Call it while no
 * file is being opened: the list it replaces may be in use.
 */
int data_set(const char *name);
/*
 * The format in the data's data.version (data_format.h), the set's when it
 * has its own. Data made before the file came is format 1.
 */
int data_format(void);
/* The set's name ("" for the main set) and how many files it has */
const char *data_set_name(void);
int data_set_files(void);
/*
 * The path of the data file named by fmt, a path below DATA_DIR such as
 * "zones/%d.msg": the set's copy when the set has one. Returns out.
 */
char *data_path(char *out, size_t n, const char *fmt, ...)
	__attribute__((format(printf, 3, 4)));
/* A data file's path, held by value for DATA_FILE */
struct data_file {
	char path[DATA_PATH];
};
struct data_file data_file(const char *fmt, ...)
	__attribute__((format(printf, 1, 2)));
/*
 * data_path for a path passed straight to a function, which must not keep
 * it: fopen(DATA_FILE("items.bin"), "rb")
 */
#define DATA_FILE(...) (data_file(__VA_ARGS__).path)
