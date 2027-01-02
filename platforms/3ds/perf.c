/*
 * Frame timing and its tests (perf.h).
 *
 * citro3d keeps a frame's commands queued until C3D_FrameEnd, so the
 * GPU only starts once the CPU has built the whole frame. PERF_EARLY
 * starts the queue at each split instead. A running queue takes new
 * entries as they come, and citro3d swaps the screens only when the
 * queue drains after C3D_FrameEnd.
 *
 * The GPU reads what the CPU wrote before each split, so the split
 * writes the linear heap's cached lines out to memory first. It only
 * cleans them. C3D_FrameEnd's flush also empties the cache, and doing
 * that at each split leaves the CPU's next work to read memory again.
 */
#include "perf.h"
#include "page.h"

#include <math.h>
#include <string.h>

static const char *const g_names[PERF_TESTS] = {
	[PERF_EARLY] = "GPU early",
	[PERF_FLUSH] = "early, caches emptied",
	[PERF_AS_IS] = "GPU late",
	[PERF_QUARTER] = "quarter pixels",
	[PERF_NO_CHARS] = "no characters",
	[PERF_NO_SKY] = "no sky",
	[PERF_NO_WEATHER] = "no weather",
};

/* the GPU late by default: GPU early is suspected of freezing the system */
static enum perf_test g_test = PERF_AS_IS;
/* the most commands a frame queued: citro3d has room for 32 */
static u32 g_queued;
static u64 g_part[PERF_PARTS];
static u32 g_batches;
/* when the GPU was first given this frame's work, and the frame ended */
static u64 g_start, g_ended;
/* the GPU from its start to its drain, and from the frame's end */
static u64 g_span, g_after;
/* the last frame's work before drawing, and when its draw began */
static u64 g_pre, g_begun;
static float g_need, g_gpu_need;
#define GPU_FRAMES 4 /* g_gpu_need is smoothed over these */

enum perf_test perf_test(void)
{
	return g_test;
}

const char *perf_name(void)
{
	return g_names[g_test];
}

enum perf_test perf_step(int dir)
{
	g_test = (g_test + PERF_TESTS + dir) % PERF_TESTS;
	log_line("test: %s\n", g_names[g_test]);
	return g_test;
}

void perf_begin(void)
{
	u64 drained;

	/*
	 * C3D_FrameBegin waits for the last frame's queue to drain and for
	 * the frame rate's pace, so when it returns is a bound on the GPU's
	 * time, logged as such. The frame budget takes citro3d's own time
	 * for the GPU instead (gpu_needed()). A callback of our own on
	 * citro3d's queue crashed the HOME Menu.
	 */
	C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
	drained = svcGetSystemTick();
	if (g_start && drained > g_start) {
		g_span += drained - g_start;
		if (drained > g_ended)
			g_after += drained - g_ended;
	}
	g_start = 0;
	g_begun = svcGetSystemTick();
}

/*
 * citro3d's time is of the last frame the GPU finished, the one before
 * this. What the GPU did of it before C3D_FrameEnd is in the draw.
 */
static void gpu_needed(void)
{
	float ms = 1000.0f / SYSCLOCK_ARM11;
	float tail = C3D_GetDrawingTime() - (g_ended - g_start) * ms;
	float need = (g_ended - g_begun) * ms + fmaxf(0.0f, tail);

	g_gpu_need += (need - g_gpu_need) / GPU_FRAMES;
}

void perf_end(void)
{
	u64 t = svcGetSystemTick();

	C3D_FrameEnd(0);
	if (__C3D_Context.numEntries > g_queued)
		g_queued = __C3D_Context.numEntries;
	g_ended = svcGetSystemTick();
	if (!g_start)
		g_start = g_ended;
	g_part[PERF_END] += g_ended - t;
	g_need = (g_ended - g_begun + g_pre) * 1000.0f / SYSCLOCK_ARM11;
	gpu_needed();
}

float perf_need_ms(void)
{
	return g_need;
}

float perf_gpu_need_ms(void)
{
	return g_gpu_need;
}

void perf_split(void)
{
	u64 t = svcGetSystemTick();

	static int cleaned = 1;

	if (g_test != PERF_EARLY && g_test != PERF_FLUSH) {
		C3D_FrameSplit(0);
		return;
	}
	if (g_test != PERF_FLUSH && cleaned &&
	    R_FAILED(svcStoreProcessDataCache(CUR_PROCESS_HANDLE,
					      __ctru_linear_heap,
					      __ctru_linear_heap_size))) {
		log_line("cleaning the cache failed: flushing it instead\n");
		cleaned = 0;
	}
	if (g_test == PERF_FLUSH || !cleaned)
		GSPGPU_FlushDataCache((void *)__ctru_linear_heap,
				      __ctru_linear_heap_size);
	C3D_FrameSplit(GX_CMDLIST_FLUSH);
	if (!g_start)
		g_start = svcGetSystemTick();
	gxCmdQueueRun(&__C3D_Context);
	g_part[PERF_SPLIT] += svcGetSystemTick() - t;
}

void perf_viewport(C3D_RenderTarget *target)
{
	if (g_test == PERF_QUARTER)
		C3D_SetViewport(0, 0, target->frameBuf.width / 2,
				target->frameBuf.height / 2);
}

void perf_add(enum perf_part part, u64 ticks)
{
	g_part[part] += ticks;
}

void perf_count(u32 batches)
{
	g_batches += batches;
}

void perf_marks(const u64 mark[6])
{
	g_part[PERF_INPUT] += mark[4] - mark[0];
	g_part[PERF_NET] += mark[1] - mark[4];
	g_part[PERF_CELLS] += mark[2] - mark[1];
	g_part[PERF_CROWD] += mark[3] - mark[2];
	g_part[PERF_GEAR] += mark[5] - mark[3];
	g_pre = mark[5] - mark[0];
}

void perf_log(u32 frames)
{
	const float ms = 1000.0f / SYSCLOCK_ARM11 / frames;
	const u64 *p = g_part;

	log_line("  %s: input %.1f, net %.1f, cells %.1f, crowd %.1f, ",
		 g_names[g_test], p[PERF_INPUT] * ms, p[PERF_NET] * ms,
		 p[PERF_CELLS] * ms, p[PERF_CROWD] * ms);
	log_line("gear %.1f, chars drawn %.1f, splits %.1f, end %.1f, ",
		 p[PERF_GEAR] * ms, p[PERF_CHARS] * ms, p[PERF_SPLIT] * ms,
		 p[PERF_END] * ms);
	log_line("GPU %.1f from its start, %.1f past the end ms, ", g_span * ms,
		 g_after * ms);
	log_line("%lu batches, %lu queued at most\n",
		 (unsigned long)(g_batches / frames), (unsigned long)g_queued);
	memset(g_part, 0, sizeof(g_part));
	g_span = 0;
	g_after = 0;
	g_batches = 0;
}
