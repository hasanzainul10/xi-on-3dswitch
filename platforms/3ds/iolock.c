/* The background threads' file lock (iolock.h). */
#include <3ds.h>

#include <errno.h>

#include "iolock.h"
#include "page.h"

/* all zero, as RecursiveLock_Init() leaves one */
static RecursiveLock g_lock;
/* how many io_lock_first() wait for the lock */
static int g_first;
#define STEP_ASIDE_NS 1000000LL

void io_lock(void)
{
	RecursiveLock_Lock(&g_lock);
}

void io_unlock(void)
{
	RecursiveLock_Unlock(&g_lock);
}

void io_lock_first(void)
{
	__atomic_add_fetch(&g_first, 1, __ATOMIC_ACQ_REL);
	RecursiveLock_Lock(&g_lock);
	__atomic_sub_fetch(&g_first, 1, __ATOMIC_ACQ_REL);
}

void io_lock_after(void)
{
	while (__atomic_load_n(&g_first, __ATOMIC_ACQUIRE))
		svcSleepThread(STEP_ASIDE_NS);
	RecursiveLock_Lock(&g_lock);
}

#define OPEN_TRIES 5
#define OPEN_WAIT_NS 30000000LL

FILE *io_fopen(const char *path, const char *mode)
{
	FILE *f = fopen(path, mode);

	for (int i = 1; !f && i < OPEN_TRIES; ++i) {
		int code = errno;

		/* a file that is not there stays so */
		if (code == ENOENT)
			break;
		log_line("%s: open failed, error %d (try %d)\n", path, code,
			 i);
		svcSleepThread(OPEN_WAIT_NS);
		f = fopen(path, mode);
	}
	return f;
}
