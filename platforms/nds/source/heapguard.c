/* SPDX-License-Identifier: MIT */
/*
 * The heap guard of heapguard.h. The linker sends every call of malloc,
 * calloc, realloc and free here (-Wl,--wrap), from our code and the
 * libraries alike. A block from memalign is not guarded: free hands it
 * on as it is.
 *
 * A fault found inside free is only noted, as free runs inside printf
 * and the network stack. heapguard_check() writes it to the log.
 */
#ifdef HEAPGUARD

#include <stdint.h>
#include <string.h>

#include <nds.h>

#include "heapguard.h"
#include "page.h"

#define LIVE 0x4C495645u
#define DEAD 0x44454144u
#define SEED 0x5A5A5A5Au
#define TAIL 8
#define TAIL_BYTE 0xFD
#define FILL 0xDD
/* freed blocks wait here, so a write after the free is seen */
#define WAIT_BYTES (512 * 1024)
#define WAIT_MAX 2048
/* freed blocks whose fill is checked each frame */
#define WAIT_CHECKS 16
#define RAM_LO 0x02000000u
#define RAM_HI 0x03000000u

/* 32 bytes, so the block keeps malloc's 8-byte alignment */
struct guard {
	struct guard *prev, *next;
	uint32_t size;
	uint32_t caller;
	uint32_t frame;
	uint32_t magic;
	uint32_t sum;
	uint32_t freer;
};

enum fault_kind {
	FAULT_NONE,
	FAULT_TAIL,
	FAULT_HEAD,
	FAULT_LINK,
	FAULT_AFTER_FREE,
	FAULT_TWICE,
};

static const char *const fault_name[] = {
	"",
	"written past its end",
	"its guard before it is broken",
	"the list of blocks is broken after",
	"written after it was freed",
	"freed twice",
};

static struct guard *live;
static struct guard *waiting[WAIT_MAX];
static int wait_head, wait_count, wait_next;
static uint32_t wait_bytes;
static uint32_t frame, blocks;

static struct {
	enum fault_kind kind;
	struct guard *g;
	uint32_t by;
	uint32_t frame;
	int offset;
} fault;

static bool ram(const void *p)
{
	uintptr_t a = (uintptr_t)p;

	return a >= RAM_LO && a < RAM_HI && !(a & 3);
}

static uint32_t sum(const struct guard *g)
{
	return (uint32_t)(uintptr_t)g ^ g->size ^ g->caller ^ SEED;
}

static bool head_ok(const struct guard *g, uint32_t magic)
{
	return g->magic == magic && g->sum == sum(g) && g->size < RAM_HI;
}

static unsigned char *tail(struct guard *g)
{
	return (unsigned char *)(g + 1) + g->size;
}

static bool tail_ok(struct guard *g)
{
	unsigned char *t = tail(g);
	int i;

	for (i = 0; i < TAIL; i++)
		if (t[i] != TAIL_BYTE)
			return false;
	return true;
}

static void note(enum fault_kind kind, struct guard *g, uint32_t by, int off)
{
	if (fault.kind)
		return;
	fault.kind = kind;
	fault.g = g;
	fault.by = by;
	fault.frame = frame;
	fault.offset = off;
}

static bool listed(const struct guard *g)
{
	const struct guard *at;
	uint32_t n = 0;

	for (at = live; at && ram(at) && n <= blocks; at = at->next, n++)
		if (at == g)
			return true;
	return false;
}

static void *guard(struct guard *g, size_t size, uint32_t caller)
{
	int ime;

	if (!g)
		return NULL;
	g->size = size;
	g->caller = caller;
	g->frame = frame;
	g->magic = LIVE;
	g->sum = sum(g);
	g->freer = 0;
	memset(tail(g), TAIL_BYTE, TAIL);
	ime = enterCriticalSection();
	g->prev = NULL;
	g->next = live;
	if (live)
		live->prev = g;
	live = g;
	blocks++;
	leaveCriticalSection(ime);
	return g + 1;
}

static void *alloc(size_t size, uint32_t caller)
{
	if (size > RAM_HI - RAM_LO)
		return NULL;
	return guard(__real_malloc(sizeof(struct guard) + size + TAIL), size,
		     caller);
}

/* the first byte of a waiting block that is no longer FILL, or -1 */
static int changed(struct guard *g)
{
	const unsigned char *p = (const unsigned char *)(g + 1);
	uint32_t i;

	for (i = 0; i < g->size; i++)
		if (p[i] != FILL)
			return (int)i;
	return -1;
}

static void release_oldest(void)
{
	struct guard *g = waiting[wait_head];
	int off = changed(g);

	waiting[wait_head] = NULL;
	wait_head = (wait_head + 1) % WAIT_MAX;
	wait_count--;
	wait_bytes -= g->size;
	/* a block written after the free is kept, so the report can show it */
	if (off >= 0 || !tail_ok(g)) {
		note(FAULT_AFTER_FREE, g, g->freer, off);
		return;
	}
	__real_free(g);
}

/* false when p is not a guarded block, and is someone else's */
static bool give_back(void *p, uint32_t caller)
{
	struct guard *g = (struct guard *)p - 1;
	int ime;

	if (head_ok(g, DEAD)) {
		note(FAULT_TWICE, g, caller, 0);
		return true;
	}
	if (!head_ok(g, LIVE)) {
		if (!listed(g))
			return false;
		note(FAULT_HEAD, g, caller, 0);
		return true;
	}
	if (!tail_ok(g)) {
		note(FAULT_TAIL, g, caller, 0);
		return true;
	}
	ime = enterCriticalSection();
	if (g->prev)
		g->prev->next = g->next;
	else
		live = g->next;
	if (g->next)
		g->next->prev = g->prev;
	blocks--;
	leaveCriticalSection(ime);
	g->magic = DEAD;
	g->freer = caller;
	g->sum = sum(g);
	memset(g + 1, FILL, g->size);
	while (wait_count &&
	       (wait_count == WAIT_MAX || wait_bytes + g->size > WAIT_BYTES))
		release_oldest();
	waiting[(wait_head + wait_count) % WAIT_MAX] = g;
	wait_count++;
	wait_bytes += g->size;
	return true;
}

void *__wrap_malloc(size_t size)
{
	return alloc(size, (uint32_t)__builtin_return_address(0));
}

void *__wrap_calloc(size_t n, size_t size)
{
	void *p;

	if (size && n > (RAM_HI - RAM_LO) / size)
		return NULL;
	p = alloc(n * size, (uint32_t)__builtin_return_address(0));
	if (p)
		memset(p, 0, n * size);
	return p;
}

void __wrap_free(void *p)
{
	if (p && !give_back(p, (uint32_t)__builtin_return_address(0)))
		__real_free(p);
}

void *__wrap_realloc(void *p, size_t size)
{
	uint32_t caller = (uint32_t)__builtin_return_address(0);
	struct guard *g = (struct guard *)p - 1;
	void *n;

	if (!p)
		return alloc(size, caller);
	if (head_ok(g, DEAD)) {
		note(FAULT_TWICE, g, caller, 0);
		return NULL;
	}
	if (!head_ok(g, LIVE) && !listed(g))
		return __real_realloc(p, size);
	if (!size) {
		give_back(p, caller);
		return NULL;
	}
	n = alloc(size, caller);
	if (!n)
		return NULL;
	memcpy(n, p, size < g->size ? size : g->size);
	give_back(p, caller);
	return n;
}

static void dump(const char *what, const unsigned char *p, int n)
{
	char line[3 * 32 + 1];
	int i;

	for (i = 0; i < n && i < 32; i++)
		snprintf(line + 3 * i, 4, " %02x", p[i]);
	log_line("heap guard: %s:%s\n", what, line);
}

/* the live block that ends nearest below g, the likely writer */
static void nearest_below(const struct guard *g)
{
	const struct guard *at, *best = NULL;
	uint32_t n = 0;

	for (at = live; at && ram(at) && n <= blocks; at = at->next, n++)
		if (at < g && (!best || at > best))
			best = at;
	if (!best)
		return;
	log_line(
		"heap guard: the block below is %08lx, %lu bytes, from %08lx at frame %lu, %ld bytes below\n",
		(unsigned long)(uintptr_t)(best + 1), (unsigned long)best->size,
		(unsigned long)best->caller, (unsigned long)best->frame,
		(long)((const char *)g - (const char *)(best + 1) -
		       (long)best->size));
}

static void report(void)
{
	struct guard *g = fault.g;
	int i;

	if (!g) {
		log_line(
			"heap guard: the list's first block is broken: %08lx\n",
			(unsigned long)(uintptr_t)live);
		goto flush;
	}
	log_line("heap guard: block %08lx %s, seen at frame %lu\n",
		 (unsigned long)(uintptr_t)(g + 1), fault_name[fault.kind],
		 (unsigned long)fault.frame);
	log_line(
		"heap guard: header %08lx %08lx size %lu from %08lx frame %lu magic %08lx sum %08lx freed by %08lx\n",
		(unsigned long)(uintptr_t)g->prev,
		(unsigned long)(uintptr_t)g->next, (unsigned long)g->size,
		(unsigned long)g->caller, (unsigned long)g->frame,
		(unsigned long)g->magic, (unsigned long)g->sum,
		(unsigned long)g->freer);
	if (fault.by)
		log_line("heap guard: found by the call from %08lx\n",
			 (unsigned long)fault.by);
	if (fault.kind == FAULT_TAIL || fault.kind == FAULT_AFTER_FREE)
		dump("bytes after its end", tail(g), TAIL);
	if (fault.kind == FAULT_AFTER_FREE && fault.offset >= 0) {
		log_line("heap guard: first byte written at offset %d\n",
			 fault.offset);
		dump("from there",
		     (const unsigned char *)(g + 1) + fault.offset,
		     g->size - fault.offset < 32 ? g->size - fault.offset : 32);
	}
	if (fault.kind == FAULT_HEAD || fault.kind == FAULT_LINK) {
		dump("its header", (const unsigned char *)g, 32);
		nearest_below(g);
	}
flush:
	log_line("heap guard: %lu blocks live, %d waiting\n",
		 (unsigned long)blocks, wait_count);
	/* the log reaches the card only a second after its last flush */
	for (i = 0; i < 70; i++)
		cothread_yield_irq(IRQ_VBLANK);
	log_line("heap guard: stopped\n");
}

static void walk(void)
{
	struct guard *g, *prev = NULL;
	uint32_t n = 0;

	for (g = live; g; prev = g, g = g->next, n++) {
		if (!ram(g) || n > blocks) {
			note(FAULT_LINK, prev, 0, 0);
			return;
		}
		if (!head_ok(g, LIVE)) {
			note(FAULT_HEAD, g, 0, 0);
			return;
		}
		if (!tail_ok(g)) {
			note(FAULT_TAIL, g, 0, 0);
			return;
		}
	}
}

static void check_waiting(void)
{
	int i, off;

	for (i = 0; i < WAIT_CHECKS && i < wait_count; i++) {
		struct guard *g;

		wait_next = (wait_next + 1) % wait_count;
		g = waiting[(wait_head + wait_next) % WAIT_MAX];
		off = changed(g);
		if (off >= 0 || !tail_ok(g) || !head_ok(g, DEAD)) {
			note(FAULT_AFTER_FREE, g, g->freer, off);
			return;
		}
	}
}

bool heapguard_check(void)
{
	static bool told;

	if (!frame++)
		log_line("heap guard on\n");
	if (!fault.kind)
		walk();
	if (!fault.kind)
		check_waiting();
	if (!fault.kind)
		return true;
	if (!told) {
		told = true;
		report();
	}
	return false;
}

#endif
