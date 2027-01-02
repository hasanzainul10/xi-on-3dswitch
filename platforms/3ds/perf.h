/*
 * Where a frame's time goes, and tests that change one thing to see
 * what limits it (perf.c). Config's "Performance test" picks the test.
 * Each change is logged, and each 30 frames add a line of parts to
 * zone_log.txt.
 */
#ifndef PERF_H
#define PERF_H

#include <3ds.h>
#include <citro3d.h>

enum perf_test {
	/* the GPU starts on each part of the frame as it is handed over */
	PERF_EARLY,
	/* as PERF_EARLY, each split also emptying the CPU's caches */
	PERF_FLUSH,
	/* the GPU starts on the frame when it ends */
	PERF_AS_IS,
	/* the world drawn on a quarter of the top screen's pixels */
	PERF_QUARTER,
	/* no characters posed or drawn */
	PERF_NO_CHARS,
	/* the sky's colour alone: no clouds, stars, sun or moon */
	PERF_NO_SKY,
	/* no weather's particles, and no water the zone's generators make */
	PERF_NO_WEATHER,
	PERF_TESTS
};

/* the frame's work before drawing, as the main loop marks it */
enum perf_part {
	PERF_INPUT,
	PERF_NET,
	PERF_CELLS,
	PERF_CROWD,
	PERF_GEAR,
	PERF_CHARS,
	PERF_SPLIT,
	PERF_END,
	PERF_PARTS
};

enum perf_test perf_test(void);
const char *perf_name(void);
/* the next test (dir 1) or the one before (-1), logged */
enum perf_test perf_step(int dir);

/* C3D_FrameBegin and C3D_FrameEnd for the main loop's frames */
void perf_begin(void);
void perf_end(void);
/*
 * The milliseconds the CPU needed for the last frame, and those from the
 * start of its draw to the GPU's end, smoothed over a few frames. Past
 * 33.3 of either, the frame missed its vblank.
 */
float perf_need_ms(void);
float perf_gpu_need_ms(void);
/* hands the frame's commands so far to the GPU */
void perf_split(void);
/* after C3D_FrameDrawOn(target) for the world */
void perf_viewport(C3D_RenderTarget *target);

void perf_add(enum perf_part part, u64 ticks);
/* the world's batches drawn this frame */
void perf_count(u32 batches);
/*
 * The marks the main loop takes before drawing: its start, after the
 * net, the cells, the crowd and the gear, then where the net began and
 * the gear's end
 */
void perf_marks(const u64 mark[6]);
void perf_log(u32 frames);

/*
 * citro3d 1.7's context (source/internal.h) starts with its command
 * queue, which citro3d gives no other way to reach. The linear heap is
 * what C3D_FrameEnd flushes.
 */
extern gxCmdQueue_s __C3D_Context;
extern u32 __ctru_linear_heap, __ctru_linear_heap_size;

#endif
