/*
 * One lock the background readers and writers take around their file
 * work, so that only one of them is in the C library's file code at a
 * time: the sound effects' loader (audio.c), the effects' and battle
 * motions' readers and the log's writer.
 */
#ifndef IOLOCK_H
#define IOLOCK_H

#include <3ds.h>

#include <stdio.h>

void io_lock(void);
void io_unlock(void);
/*
 * The lock for a read the player waits on (a spell's effect): the
 * readers that take io_lock_after() let it go first.
 */
void io_lock_first(void);
/* The lock, once no io_lock_first() waits for it (the models' reads) */
void io_lock_after(void);
/*
 * fopen() that asks again when the card refuses a file that is there:
 * it fails now and then while other files are open. The code is logged
 * once a file.
 */
FILE *io_fopen(const char *path, const char *mode);

/*
 * A file the main thread reads now and then. The 3DS allows a program
 * about twenty open files, the offline game's server among them, so this
 * one is closed when it has not been read for a while, or when another
 * file is refused, and opened again at the next read. All zero is none.
 */
struct io_idle {
	char path[160];
	FILE *f;
	u64 used;
	struct io_idle *next;
	int listed;
};

/* 1 with the file at path in s, or 0 with none */
int io_idle_open(struct io_idle *s, const char *path);
/* how many of the n bytes at at were read */
size_t io_idle_read(struct io_idle *s, u32 at, void *out, size_t n);
u32 io_idle_size(struct io_idle *s);
void io_idle_shut(struct io_idle *s);
/* each frame: closes those not read for a while */
void io_idle_tick(void);
/* closes them all, before a zone's files are opened */
void io_idle_rest(void);

#endif
