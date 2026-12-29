/* The background threads' file lock (iolock.h). */
#include <3ds.h>

#include <errno.h>
#include <string.h>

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

/* the main thread's, which alone touches the list */
static struct io_idle *g_idle;
static u32 g_main;
/* a background open was refused: the main thread closes what it can */
static int g_wanted;
#define IDLE_MS 3000

void io_idle_rest(void)
{
	for (struct io_idle *s = g_idle; s; s = s->next) {
		if (s->f)
			fclose(s->f);
		s->f = NULL;
	}
}

void io_idle_tick(void)
{
	u64 now = osGetTime();

	if (!g_main)
		svcGetThreadId(&g_main, CUR_THREAD_HANDLE);
	if (__atomic_exchange_n(&g_wanted, 0, __ATOMIC_ACQ_REL)) {
		io_idle_rest();
		return;
	}
	for (struct io_idle *s = g_idle; s; s = s->next)
		if (s->f && now - s->used > IDLE_MS) {
			fclose(s->f);
			s->f = NULL;
		}
}

static void refused(void)
{
	u32 self = 0;

	svcGetThreadId(&self, CUR_THREAD_HANDLE);
	if (g_main && self == g_main)
		io_idle_rest();
	else
		__atomic_store_n(&g_wanted, 1, __ATOMIC_RELEASE);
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
		refused();
		svcSleepThread(OPEN_WAIT_NS);
		f = fopen(path, mode);
	}
	return f;
}

int io_idle_open(struct io_idle *s, const char *path)
{
	io_idle_shut(s);
	s->f = io_fopen(path, "rb");
	if (!s->f)
		return 0;
	snprintf(s->path, sizeof(s->path), "%s", path);
	s->used = osGetTime();
	if (!s->listed) {
		s->listed = 1;
		s->next = g_idle;
		g_idle = s;
	}
	return 1;
}

static int awake(struct io_idle *s)
{
	if (!s->path[0])
		return 0;
	if (!s->f)
		s->f = io_fopen(s->path, "rb");
	s->used = osGetTime();
	return s->f != NULL;
}

size_t io_idle_read(struct io_idle *s, u32 at, void *out, size_t n)
{
	if (!awake(s) || fseek(s->f, (long)at, SEEK_SET))
		return 0;
	return fread(out, 1, n, s->f);
}

u32 io_idle_size(struct io_idle *s)
{
	long n;

	if (!awake(s) || fseek(s->f, 0, SEEK_END))
		return 0;
	n = ftell(s->f);
	return n > 0 ? (u32)n : 0;
}

void io_idle_shut(struct io_idle *s)
{
	if (s->f)
		fclose(s->f);
	s->f = NULL;
	s->path[0] = 0;
}
