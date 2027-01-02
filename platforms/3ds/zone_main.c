/*
 * A zone viewer for the New 3DS: one FFXI zone, converted on the PC
 * (tools/zone3ds.py), drawn with citro3d. It answers one question: can a
 * client written for the 3DS draw FFXI's zones fast enough.
 *
 * The pack is read whole into linear memory, where the GPU draws its
 * vertices and indices in place. It comes from sdmc:/3ds/xizone/zone.xz3
 * if there is one, else from the RomFS. Signed in, each zone the server
 * puts us in reads its own (zone_pack()). Each batch's 16-bit positions and
 * texture coordinates are scaled back by uniforms. A cell past the far
 * distance draws its far models.
 *
 * Controls: circle pad moves, C-stick (or ABXY) looks, L and R go down
 * and up, D-pad up and down change speed, D-pad left and right change the
 * far models' distance, ZL turns the characters on and off, ZR brings the
 * animated characters (anim.c) in front of the camera, START logs out
 * (a second START quits at once). A touch of the bottom screen's top
 * strip asks a local server for a zone
 * (ask_zone()), of the rest of its left half turns the characters' far
 * versions on and off, of its right half changes the draw distance. The
 * bottom screen shows the frame's cost.
 *
 * Signed in, walking our character, the buttons are the game's (pad()):
 * the circle pad runs, the C-stick looks, A confirms, B cancels, the
 * D-pad goes from target to target, L autoruns, R held is two more
 * hotbar layers, SELECT hides the numbers, START logs out.
 */
#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <sys/stat.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <malloc.h>

#include "anim.h"
#include "charcopy.h"
#include "chars.h"
#include "collide.h"
#include "datadir.h"
#include "data_format.h"
#include "audio.h"
#include "shadows.h"
#include "sky.h"
#include "skydome.h"
#include "chronicle.h"
#include "progress.h"
#include "event.h"
#include "gear.h"
#include "homepoint.h"
#include "net/account.h"
#include "net/card.h"
#include "net/json.h"
#include "net/local.h"
#include "net/session.h"
#include "net/update.h"
#include "net/xifo.h"
#include "iolock.h"
#include "hotbar.h"
#include "kb.h"
#include "tags.h"
#include "ui.h"
#include "page.h"
#include "menus.h"
#include "walk.h"
#include "emote.h"
#include "fish.h"
#include "logchan.h"
#include "../../third_party/qrcodegen/qrcodegen.h"
#include "qrscan.h"
#include "tabslots.h"
#include "strip.h"
#include "notice.h"
#include "ship.h"
#include "way.h"
#include "waygrid.h"
#include "perf.h"
#include "build_id.h"

#define CLEAR_COLOR 0x8AB4E0FF
#define DISPLAY_TRANSFER_FLAGS                                 \
	(GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | \
	 GX_TRANSFER_RAW_COPY(0) |                             \
	 GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |        \
	 GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |        \
	 GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))
/*
 * 16-bit x, y, z, two bytes of normal, 16-bit u, v, then RGBA bytes. The
 * attributes fill the stride exactly: the PICA200 finds each one from the
 * sizes of those before it.
 */
#define VERTEX 16
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

/*
 * The heap holds the models' motions and the characters' frames; linear
 * memory, for the GPU, the zone's textures and the cells near (as many
 * as fit) and the characters' meshes
 */
#ifdef XI_LOCAL_SERVER
/*
 * The offline server (net/local.h) shares the heap. With its code (about
 * 27 MB) both fit a retail New 3DS's 124 MB: linear memory gives up 8 MB.
 * The Forever Offline server's modules and squad need 7 MB more, which
 * costs some zone cells and characters drawn far away.
 */
#ifndef LOCAL_HEAP_MB
#define LOCAL_HEAP_MB 62u
#define LOCAL_LINEAR_MB 32u
#endif
u32 __ctru_heap_size = LOCAL_HEAP_MB << 20;
u32 __ctru_linear_heap_size = LOCAL_LINEAR_MB << 20;
#else
u32 __ctru_heap_size = 20u << 20;
u32 __ctru_linear_heap_size = 40u << 20;
#endif

static unsigned long heap_free_kb(void)
{
	return (unsigned long)((__ctru_heap_size - mallinfo().uordblks) >> 10);
}

struct pack_head {
	char magic[8];
	float cam[3], fwd[3], up[3];
	u32 ntex, ncell, nbatch, tex_start, geo_start, geo_bytes;
};

struct pack_tex {
	u32 format, width, height, levels, offset, bytes;
};

struct pack_cell {
	float lo[3], hi[3];
	u32 near_first, near_count, far_first, far_count;
};

struct pack_batch {
	u32 tex, flags, verts, indices, voff, ioff;
	float org[3], scale, uvs[2], uvo[2];
};

enum { B_ATEST = 1, B_BLEND = 2, B_CLAMP = 4 };
/*
 * Its vertices' alpha counts, and with B_ALPHA2X is doubled (0x80 is
 * whole, as the game's). With B_ALPHA4X the texture's is doubled too: a
 * zone pack's blended batches, whose textures keep 0x80 for whole. The
 * grass laid over the ground hides the edges of the dirt under it so.
 */
enum { B_VALPHA = 8, B_ALPHA2X = 16, B_ALPHA4X = 32 };
/* a pack's batch whose vertices have normals (an older pack's have none) */
#define B_NORMALS 64
/* how far toward the eye blended ground is drawn, as a share (draw_with) */
#define GROUND_PULL 0.996f

static u8 *g_pack;
/*
 * A leaf of a door the server opens (XZ3P0003): its tag, its hinge, the
 * way it turns, and its batches, which no cell lists
 */
struct pack_door {
	char tag[4];
	float hinge[3], turn;
	u32 first, count;
};

static const struct pack_head *g_head;
static const struct pack_tex *g_tex_table;
static const struct pack_cell *g_cells;
static const struct pack_batch *g_batches;
static const struct pack_door *g_doors;
static u32 g_ndoor;
/* the doors' geometry, read with the pack, from g_door_lo on */
static u8 *g_door_mem;
static u32 g_door_lo;
#define DOOR_LEAVES 256
static float g_door_angle[DOOR_LEAVES];
static C3D_Tex *g_tex;

static DVLB_s *g_dvlb;
static shaderProgram_s g_prog;
static int g_u_proj, g_u_view, g_u_uv, g_u_place, g_u_side, g_u_high, g_u_lit;

static float g_pos[3], g_yaw, g_pitch, g_up; /* g_up: +1 or -1 on y */
static float g_far = 240.0f, g_lod = 64.0f, g_speed = 8.0f;
/* the characters' draw distance, apart from the zone's */
static float g_char_far = 30.0f;
static int g_chars_on = 1;
static int g_comb; /* the combiner set: 1 textured, 0 not, -1 not known */
static u32 g_cdraws, g_ctris; /* the characters' draws and triangles */
static float g_dt; /* this frame's seconds, for the animated characters */

/*
 * Config's Controls: L and R swapped with ZL and ZR, and the C-stick's
 * camera turned the other way on either axis. Every key the viewer reads
 * goes through keys_down(), keys_held() and keys_up().
 */
static int g_swap_lr, g_invert_x, g_invert_y;

static u32 swap_lr(u32 k)
{
	u32 l = k & KEY_L, r = k & KEY_R, zl = k & KEY_ZL, zr = k & KEY_ZR;

	if (!g_swap_lr)
		return k;
	k &= ~(u32)(KEY_L | KEY_R | KEY_ZL | KEY_ZR);
	return k | (l ? KEY_ZL : 0) | (r ? KEY_ZR : 0) | (zl ? KEY_L : 0) |
	       (zr ? KEY_R : 0);
}

static u32 keys_down(void)
{
	return swap_lr(hidKeysDown());
}

static u32 keys_held(void)
{
	return swap_lr(hidKeysHeld());
}

static u32 keys_up(void)
{
	return swap_lr(hidKeysUp());
}

/*
 * s with the shoulder keys' names swapped as g_swap_lr swaps the keys:
 * ZL for L, R for ZR and so on, for the hints. Four results are kept,
 * so a few may be used at once.
 */
static const char *keys_named(const char *s)
{
	static char buf[4][128];
	static int next;
	char *out = buf[next];
	size_t n = 0;

	if (!g_swap_lr || !s)
		return s;
	next = (next + 1) % 4;
	for (size_t i = 0; s[i] && n + 3 < sizeof(buf[0]); ++i) {
		int before = i > 0 && isalpha((unsigned char)s[i - 1]);

		if (s[i] == 'Z' && (s[i + 1] == 'L' || s[i + 1] == 'R') &&
		    !before && !isalpha((unsigned char)s[i + 2])) {
			out[n++] = s[++i];
		} else if ((s[i] == 'L' || s[i] == 'R') && !before &&
			   !isalpha((unsigned char)s[i + 1])) {
			out[n++] = 'Z';
			out[n++] = s[i];
		} else {
			out[n++] = s[i];
		}
	}
	out[n] = 0;
	return out;
}

/* the C-stick, as the camera turns with it */
static void cstick_read(circlePosition *cs)
{
	hidCstickRead(cs);
	if (g_invert_x)
		cs->dx = -cs->dx;
	if (g_invert_y)
		cs->dy = -cs->dy;
}

/* a file read whole into the heap from this size on is logged */
#define BIG_READ (64 << 10)

static void *read_all(const char *path, size_t *size, int linear)
{
	FILE *f = io_fopen(path, "rb");
	void *p;
	long n;

	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	p = linear ? linearAlloc(n) : malloc(n);
	/* no dirty cache lines left to land on the file later */
	if (p && linear)
		GSPGPU_FlushDataCache(p, n);
	if (p && fread(p, 1, n, f) != (size_t)n) {
		if (linear)
			linearFree(p);
		else
			free(p);
		p = NULL;
	}
	fclose(f);
	*size = n;
	if (!linear && n >= BIG_READ)
		log_line("%s: %ld KB of heap%s\n", path, n >> 10,
			 p ? "" : ", none free");
	return p;
}

/* texture i, from the pack's texture data */
static void load_texture(u32 i, const u8 *data)
{
	const struct pack_tex *t = &g_tex_table[i];
	GPU_TEXCOLOR fmt = t->format ? GPU_RGBA4 : GPU_RGB565;
	C3D_Tex *tex = &g_tex[i];
	bool ok;

	if (t->levels > 1)
		ok = C3D_TexInitMipmap(tex, t->width, t->height, fmt);
	else
		ok = C3D_TexInit(tex, t->width, t->height, fmt);
	if (!ok)
		return;
	u32 room = C3D_TexCalcTotalSize(tex->size, tex->maxLevel);

	memcpy(tex->data, data + t->offset, t->bytes < room ? t->bytes : room);
	C3D_TexFlush(tex);
	C3D_TexSetFilter(tex, GPU_LINEAR, GPU_LINEAR);
	if (t->levels > 1)
		C3D_TexSetFilterMipmap(tex, GPU_LINEAR);
	C3D_TexSetWrap(tex, GPU_REPEAT, GPU_REPEAT);
}

/* no zone drawn: no cells, no textures */
static const struct pack_head g_no_pack = { .fwd = { 0.0f, 0.0f, 1.0f },
					    .up = { 0.0f, -1.0f, 0.0f } };

/*
 * Each cell's geometry is read from the pack's file when the cell comes
 * near (stream_cells()), and dropped when linear memory runs short: the
 * largest packs (zone 35's 86 MB of geometry) do not fit whole. The pack
 * keeps a cell's batches, and so its geometry, in one run. A thread of
 * its own reads, as the card is slow; the main thread alone allocates
 * and frees.
 */
enum { GEO_OUT, GEO_ASKED, GEO_IN, GEO_FAILED };

struct cell_geo {
	u32 lo, size; /* its bytes in the pack's geometry */
	u8 *mem; /* those bytes in linear memory, once asked for */
	u32 state; /* shared with the reader: state_of(), set_state() */
	u32 used; /* the frame it was last drawn in */
	float d; /* how far from the camera, this frame */
	int shown; /* its solid batches are drawn, for the eye at work */
	u8 far; /* drawn with its far models (render()) */
};

#define ASK_MAX 8
/*
 * linear memory kept for the characters and the GPU; a title with less
 * linear memory sets GEO_RESERVE_MB lower
 */
#ifndef GEO_RESERVE_MB
#define GEO_RESERVE_MB 6u
#endif
#define GEO_RESERVE (GEO_RESERVE_MB << 20)
/* cells this far past the draw distance are read too, before they show */
#define PRELOAD 16.0f
/* the cells read around a character placed, this far from it */
#define NEAR_CELLS 8.0f

static struct cell_geo *g_geo;
static FILE *g_geo_file;
static u32 g_frame, g_geo_bytes;
static u32 g_asked_bytes; /* the bytes asked for since the last log line */
static LightLock g_ask_lock;
static LightEvent g_ask_event;
static u32 g_ask[ASK_MAX], g_asks; /* the cells for the reader, in order */
static int g_reading, g_quit; /* __atomic, as the reader shares them */
static Thread g_reader;

/* the state, seen by the main thread after the bytes the reader read */
static u32 state_of(const struct cell_geo *c)
{
	return __atomic_load_n(&c->state, __ATOMIC_ACQUIRE);
}

static void set_state(struct cell_geo *c, u32 state)
{
	__atomic_store_n(&c->state, state, __ATOMIC_RELEASE);
}

static void reader(void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&g_quit, __ATOMIC_ACQUIRE)) {
		LightEvent_Wait(&g_ask_event);
		for (;;) {
			struct cell_geo *c = NULL;
			int ok;

			LightLock_Lock(&g_ask_lock);
			if (g_asks) {
				c = &g_geo[g_ask[0]];
				memmove(g_ask, g_ask + 1,
					--g_asks * sizeof(g_ask[0]));
				__atomic_store_n(&g_reading, 1,
						 __ATOMIC_RELEASE);
			}
			LightLock_Unlock(&g_ask_lock);
			if (!c)
				break;
			/*
			 * The memory may still have dirty cache lines from what
			 * held it before. Written back after the read, they
			 * would punch holes in the geometry. The console has
			 * this cache. Azahar does not.
			 */
			GSPGPU_FlushDataCache(c->mem, c->size);
			ok = !fseek(g_geo_file, g_head->geo_start + c->lo,
				    SEEK_SET) &&
			     fread(c->mem, 1, c->size, g_geo_file) == c->size;
			GSPGPU_FlushDataCache(c->mem, c->size);
			set_state(c, ok ? GEO_IN : GEO_FAILED);
			__atomic_store_n(&g_reading, 0, __ATOMIC_RELEASE);
		}
	}
}

static void start_reader(void)
{
	s32 prio = 0x30;

	LightLock_Init(&g_ask_lock);
	LightEvent_Init(&g_ask_event, RESET_ONESHOT);
	svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
	/* below the main thread, on its core: it runs while that waits */
	g_reader = threadCreate(reader, NULL, 16 * 1024, prio + 1, -2, false);
}

static void stop_reader(void)
{
	if (!g_reader)
		return;
	__atomic_store_n(&g_quit, 1, __ATOMIC_RELEASE);
	LightEvent_Signal(&g_ask_event);
	threadJoin(g_reader, U64_MAX);
	threadFree(g_reader);
	g_reader = NULL;
}

/* the reader's cells forgotten, and the one it has finished */
static void stop_reading(void)
{
	LightLock_Lock(&g_ask_lock);
	g_asks = 0;
	LightLock_Unlock(&g_ask_lock);
	while (__atomic_load_n(&g_reading, __ATOMIC_ACQUIRE))
		svcSleepThread(1000000);
}

static void drop_cell(struct cell_geo *c)
{
	linearFree(c->mem);
	g_geo_bytes -= c->size;
	c->mem = NULL;
	c->state = GEO_OUT;
}

/*
 * Room in linear memory for size more bytes: the cells farther than d
 * that the GPU is done with (none drawn in the last two frames) dropped,
 * the farthest first
 */
static int make_room(u32 size, float d)
{
	while (linearSpaceFree() < GEO_RESERVE + size) {
		struct cell_geo *far = NULL;

		for (u32 i = 0; i < g_head->ncell; ++i) {
			struct cell_geo *c = &g_geo[i];

			if (state_of(c) == GEO_IN && c->d > d &&
			    c->used + 2 <= g_frame && (!far || c->d > far->d))
				far = c;
		}
		if (!far)
			return 0;
		drop_cell(far);
	}
	return 1;
}

/*
 * Characters first (a setting, off at first): a new kind of character
 * short of linear memory shrinks g_cell_cap, the reach of the cells
 * drawn and read, and the cells past it are dropped once the GPU is done
 * with them. It grows back while CAP_ROOM is free, more than the kinds
 * keep (gear.c's KIND_FLOOR), so the two do not trade memory back and
 * forth. Off, the cells reach the draw distance.
 */
#define CAP_LEAST 60.0f
#define CAP_ROOM (13u << 20)
#define NO_CAP 1e9f
static int g_chars_first = 1;
static int g_char_shade = 1; /* characters lit from a side (a setting) */
static int g_shadows = SHADOWS_MIXED; /* a setting */
static int g_lamp_glows = 1; /* lamps' and fires' light (a setting) */
static int g_area_shade = 1; /* the zone lit from a side (a setting) */
static float g_cell_cap = NO_CAP;

/* 1 when cells past a smaller reach were dropped, or will be */
static int cap_cells(void)
{
	float far = 0.0f;
	int held = 0;

	if (!g_chars_first)
		return 0;
	/* those past the reach already go first, once the GPU is done */
	for (u32 i = 0; i < g_head->ncell; ++i) {
		struct cell_geo *c = &g_geo[i];

		if (state_of(c) != GEO_IN || c->d <= g_cell_cap)
			continue;
		if (c->used + 2 <= g_frame)
			drop_cell(c);
		else
			held = 1;
	}
	if (held)
		return 1;
	for (u32 i = 0; i < g_head->ncell; ++i)
		if (state_of(&g_geo[i]) == GEO_IN)
			far = fmaxf(far, g_geo[i].d);
	if (far * 0.9f < CAP_LEAST)
		return 0;
	g_cell_cap = far * 0.9f;
	log_line("cells reach %.0f for the characters\n", g_cell_cap);
	return 1;
}

/* the reach grown back while there is room */
static void uncap_cells(void)
{
	if (!g_chars_first || linearSpaceFree() < CAP_ROOM)
		return;
	g_cell_cap *= 1.01f;
	if (g_cell_cap > g_far + PRELOAD)
		g_cell_cap = NO_CAP;
}

/* cell i for the reader; 0 when there is no room for it yet */
static int ask(u32 i)
{
	struct cell_geo *c = &g_geo[i];
	int queued = 0;

	if (g_asks >= ASK_MAX || !make_room(c->size, c->d))
		return 0;
	c->mem = linearAlloc(c->size);
	if (!c->mem)
		return 0;
	g_geo_bytes += c->size;
	g_asked_bytes += c->size;
	c->state = GEO_ASKED;
	LightLock_Lock(&g_ask_lock);
	if (g_asks < ASK_MAX) {
		g_ask[g_asks++] = i;
		queued = 1;
	}
	LightLock_Unlock(&g_ask_lock);
	if (!queued) {
		drop_cell(c);
		return 0;
	}
	LightEvent_Signal(&g_ask_event);
	return 1;
}

static void free_pack(void)
{
	stop_reading();
	if (g_door_mem)
		linearFree(g_door_mem);
	g_door_mem = NULL;
	g_ndoor = 0;
	if (g_geo) {
		for (u32 i = 0; i < g_head->ncell; ++i)
			if (g_geo[i].mem)
				drop_cell(&g_geo[i]);
		free(g_geo);
	}
	if (g_geo_file)
		fclose(g_geo_file);
	if (g_pack) {
		for (u32 i = 0; i < g_head->ntex; ++i)
			if (g_tex[i].data)
				C3D_TexDelete(&g_tex[i]);
		free(g_tex);
		free(g_pack);
	}
	g_geo = NULL;
	g_geo_file = NULL;
	g_geo_bytes = 0;
	g_pack = NULL;
	g_tex = NULL;
	g_head = &g_no_pack;
}

/* where each cell's geometry is: from its first batch to its last */
static void find_cells(void)
{
	g_geo = calloc(g_head->ncell, sizeof(*g_geo));
	for (u32 i = 0; i < g_head->ncell; ++i) {
		const struct pack_cell *c = &g_cells[i];
		u32 first = c->near_first;
		u32 end = c->far_first + c->far_count;
		u32 lo = ~0u, hi = 0;

		if (c->near_first + c->near_count > end)
			end = c->near_first + c->near_count;
		for (u32 k = first; k < end; ++k) {
			const struct pack_batch *b = &g_batches[k];

			lo = b->voff < lo ? b->voff : lo;
			if (b->ioff + 2 * b->indices > hi)
				hi = b->ioff + 2 * b->indices;
		}
		g_geo[i].lo = hi ? lo : 0;
		g_geo[i].size = hi ? hi - lo : 0;
		g_geo[i].state = hi ? GEO_OUT : GEO_IN;
	}
}

/*
 * The doors' leaves, after the batches, and their geometry, which is the
 * last of the pack's: read whole, as no cell streams it
 */
static void load_doors(FILE *f)
{
	const u32 *n = (const u32 *)(g_batches + g_head->nbatch);
	u32 lo = ~0u, hi = 0;

	g_ndoor = *n < DOOR_LEAVES ? *n : DOOR_LEAVES;
	g_doors = (const struct pack_door *)(n + 1);
	for (u32 d = 0; d < g_ndoor; ++d) {
		g_door_angle[d] = 0.0f;
		for (u32 k = 0; k < g_doors[d].count; ++k) {
			const struct pack_batch *b =
				&g_batches[g_doors[d].first + k];
			u32 end = b->ioff + 2 * b->indices;

			lo = b->voff < lo ? b->voff : lo;
			hi = end > hi ? end : hi;
		}
	}
	if (hi <= lo) {
		g_ndoor = 0;
		return;
	}
	g_door_lo = lo;
	g_door_mem = linearAlloc(hi - lo);
	if (!g_door_mem || fseek(f, g_head->geo_start + lo, SEEK_SET) ||
	    fread(g_door_mem, 1, hi - lo, f) != hi - lo) {
		if (g_door_mem)
			linearFree(g_door_mem);
		g_door_mem = NULL;
		g_ndoor = 0;
	}
}

/*
 * 1 with path's pack in place of the last one, or 0 with none. Its index
 * and textures are read now, its geometry as it is needed.
 */
static int load_pack(const char *path)
{
	struct pack_head head;
	u8 *tex = NULL;
	u32 tex_bytes;
	FILE *f;

	free_pack();
	f = io_fopen(path, "rb");
	if (!f || fread(&head, sizeof(head), 1, f) != 1 ||
	    (memcmp(head.magic, "XZ3P0002", 8) &&
	     memcmp(head.magic, "XZ3P0003", 8)) ||
	    head.geo_start < head.tex_start) {
		printf("no zone pack %s\n", path);
		if (f)
			fclose(f);
		return 0;
	}
	tex_bytes = head.geo_start - head.tex_start;
	g_pack = malloc(head.tex_start);
	/* the textures pass through linear memory, where they go */
	tex = linearAlloc(tex_bytes);
	if (!g_pack || !tex || fseek(f, 0, SEEK_SET) ||
	    fread(g_pack, 1, head.tex_start, f) != head.tex_start ||
	    fread(tex, 1, tex_bytes, f) != tex_bytes) {
		printf("zone pack %s: not read\n", path);
		if (tex)
			linearFree(tex);
		free(g_pack);
		g_pack = NULL;
		fclose(f);
		return 0;
	}
	g_head = (const struct pack_head *)g_pack;
	g_tex_table = (const struct pack_tex *)(g_head + 1);
	g_cells = (const struct pack_cell *)(g_tex_table + g_head->ntex);
	g_batches = (const struct pack_batch *)(g_cells + g_head->ncell);
	for (u32 i = 0; i < g_head->nbatch; ++i) {
		struct pack_batch *b = (struct pack_batch *)&g_batches[i];

		if (b->flags & B_BLEND)
			b->flags |= B_VALPHA | B_ALPHA4X;
	}
	g_tex = calloc(g_head->ntex, sizeof(*g_tex));
	for (u32 i = 0; i < g_head->ntex; ++i)
		load_texture(i, tex);
	linearFree(tex);
	find_cells();
	if (!memcmp(head.magic, "XZ3P0003", 8))
		load_doors(f);
	g_geo_file = f;
	printf("zone: %lu cells, %lu batches, %lu textures, %lu KB\n",
	       g_head->ncell, g_head->nbatch, g_head->ntex,
	       (unsigned long)(g_head->geo_bytes >> 10));
	return 1;
}

static int load_shader(void)
{
	size_t size;
	u32 *bin = read_all("romfs:/zone.shbin", &size, 0);

	if (!bin)
		return 0;
	g_dvlb = DVLB_ParseFile(bin, size);
	shaderProgramInit(&g_prog);
	shaderProgramSetVsh(&g_prog, &g_dvlb->DVLE[0]);
	C3D_BindProgram(&g_prog);
	g_u_proj = shaderInstanceGetUniformLocation(g_prog.vertexShader,
						    "projection");
	g_u_view = shaderInstanceGetUniformLocation(g_prog.vertexShader,
						    "modelView");
	g_u_uv = shaderInstanceGetUniformLocation(g_prog.vertexShader, "uvxf");
	g_u_place =
		shaderInstanceGetUniformLocation(g_prog.vertexShader, "place");
	g_u_side =
		shaderInstanceGetUniformLocation(g_prog.vertexShader, "side");
	g_u_high =
		shaderInstanceGetUniformLocation(g_prog.vertexShader, "high");
	g_u_lit = shaderInstanceGetUniformLocation(g_prog.vertexShader, "lit");
	return 1;
}

static void set_attributes(void)
{
	C3D_AttrInfo *a = C3D_GetAttrInfo();

	AttrInfo_Init(a);
	AttrInfo_AddLoader(a, 0, GPU_SHORT, 3);
	AttrInfo_AddLoader(a, 1, GPU_SHORT, 2);
	AttrInfo_AddLoader(a, 2, GPU_UNSIGNED_BYTE, 4);
	AttrInfo_AddLoader(a, 3, GPU_UNSIGNED_BYTE, 2);
}

/*
 * Texture times vertex colour, twice over: FFXI's vertex colours hold 0.5
 * for full light. Alpha is the texture's (COMB_TEXTURE), or for a
 * recorded effect times the vertex's (COMB_VALPHA), doubled for a
 * model's (COMB_ALPHA2X), doubled again for blended ground
 * (COMB_ALPHA4X). With no texture the vertex colour stands alone, not
 * doubled: the PC client draws the sea so (MODULATE2X with no texture
 * bound), which comes out as its colour times the light.
 */
enum { COMB_PLAIN, COMB_TEXTURE, COMB_VALPHA, COMB_ALPHA2X, COMB_ALPHA4X };

static void set_combiner(int mode)
{
	C3D_TexEnv *env = C3D_GetTexEnv(0);

	C3D_TexEnvInit(env);
	if (mode != COMB_PLAIN) {
		C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
		C3D_TexEnvFunc(env, C3D_RGB, GPU_MODULATE);
	}
	if (mode == COMB_TEXTURE) {
		C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, 0, 0);
		C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
	} else if (mode != COMB_PLAIN) {
		C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, GPU_PRIMARY_COLOR,
			      0);
		C3D_TexEnvFunc(env, C3D_Alpha, GPU_MODULATE);
		if (mode == COMB_ALPHA2X)
			C3D_TexEnvScale(env, C3D_Alpha, GPU_TEVSCALE_2);
		else if (mode == COMB_ALPHA4X)
			C3D_TexEnvScale(env, C3D_Alpha, GPU_TEVSCALE_4);
	} else {
		C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
		C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
		return;
	}
	C3D_TexEnvScale(env, C3D_RGB, GPU_TEVSCALE_2);
}

static void start_camera(void)
{
	const float *f = g_head->fwd;

	memcpy(g_pos, g_head->cam, sizeof(g_pos));
	g_up = g_head->up[1] >= 0.0f ? 1.0f : -1.0f;
	g_yaw = atan2f(f[0], f[2]);
	g_pitch = asinf(fmaxf(-1.0f, fminf(1.0f, f[1] * g_up)));
}

static void forward(float *f)
{
	f[0] = cosf(g_pitch) * sinf(g_yaw);
	f[1] = sinf(g_pitch) * g_up;
	f[2] = cosf(g_pitch) * cosf(g_yaw);
}

/*
 * The free camera. camera() shows +x on the right whatever the zone's up
 * (as the game shows its world), so left and right are the screen's.
 */
static void move(float dt)
{
	circlePosition cp, cs;
	u32 held = keys_held();
	float f[3], step = g_speed * dt, look = 1.6f * dt;

	hidCircleRead(&cp);
	cstick_read(&cs);
	if (abs(cs.dx) > 15)
		g_yaw += look * cs.dx / 150.0f;
	if (abs(cs.dy) > 15)
		g_pitch += look * cs.dy / 150.0f;
	if (held & KEY_X)
		g_pitch += look;
	if (held & KEY_B)
		g_pitch -= look;
	if (held & KEY_Y)
		g_yaw -= look;
	if (held & KEY_A)
		g_yaw += look;
	g_pitch = fmaxf(-1.5f, fminf(1.5f, g_pitch));
	forward(f);
	if (abs(cp.dy) > 15) {
		for (int i = 0; i < 3; ++i)
			g_pos[i] += f[i] * step * cp.dy / 150.0f;
	}
	if (abs(cp.dx) > 15) {
		g_pos[0] += cosf(g_yaw) * step * cp.dx / 150.0f;
		g_pos[2] -= sinf(g_yaw) * step * cp.dx / 150.0f;
	}
	if (held & KEY_R)
		g_pos[1] += g_up * step;
	if (held & KEY_L)
		g_pos[1] -= g_up * step;
}

/*
 * Walking our character (in the zone server's hands): where it stands and
 * which way it faces, the zone server told as it changes (xinet_zone.c
 * sends our place every 400 ms)
 */
static float g_me[3], g_me_yaw;
static int g_walking, g_me_moving;
/* the entity we target (its index, -1 for none), and whether we fight it */
static int g_target = -1, g_engaged;
/* what we fight, by id: B takes the target back to it from a member's */
static u32 g_fought;
static int we_are_dead(void);
static void show_health(void);
/* the command menu open, autorun */
static int g_menu, g_autorun;
/* when START asked to log out (0 if not), and the server's logout */
static u64 g_logout_ms;
/* Co-op's Join: after this logout, Visit a world with the code */
static int g_join_next;
static u32 g_join_char; /* who travels: the character we played */
/*
 * the getting up that moving while we rest plays, which we stand still
 * for
 */
static int g_rising;
/* when we asked to stand: the server's rest may last STAND_WAIT_MS after */
static u64 g_stood_ms;
#define STAND_WAIT_MS 2000
static int g_leave;
#define LOGOUT_MS 40000
static struct xi_zone g_zone;

/*
 * How fast a character moves and its motion plays, from the server's
 * Speed and SpeedBase (0x00A, 0x00D): Speed tenths of a unit a second,
 * the motion Speed / SpeedBase times its own rate. CatsEyeXI sends 50 and
 * 50; 40 is kept until the server sends any.
 */
static u8 g_me_speed = 40, g_me_speed_base = 40;

static const char NET_STATUS[] =
	"\x1b[11;0Hzone %u: %lu pc %lu npc %lu/%lu mob, speed %u/%u\x1b[K\n";

static float units_a_second(u8 speed)
{
	return (speed ? speed : 40) * 0.1f;
}

static float motion_rate(u8 speed, u8 base)
{
	return speed && base ? (float)speed / base : 1.0f;
}
#define MAX_STEP 2.0f
/*
 * the camera this far behind at first, and the point it looks at this
 * high; L held and the C-stick up and down bring it from NEAREST to
 * FARTHEST; it stays CLEAR above the ground under it
 */
#define FOLLOW 4.5f
#define NEAREST 1.5f
#define FARTHEST 12.0f
#define CLEAR 0.4f
#define CHEST 1.2f
/*
 * ground rising more than CLIMB in the FAR_AHEAD after us is too steep
 * to walk up: stairs rise about as much as they go, cliffs more. Nor is
 * a rise of more than a little onto a face steeper than STEEPEST (its
 * normal's up part) in the AHEAD after us.
 */
#define AHEAD 0.5f
/* with the collision mesh: the most a step goes up, and the knee's height */
#define STEP_UP 0.6f
#define KNEE 0.8f
/* how far ahead a stair's next tread is looked for */
#define STAIR_AHEAD 0.5f
#define STAIR_SLOPE 1.2f
#define FAR_AHEAD 1.0f
#define CLIMB 1.4f
#define STEEPEST 0.5f
/* walls stop us this far off, and are not walls this near a door */
#define BODY 0.5f
#define DOOR_REACH 3.0f
/* a closed door (status 9; 8 is open) fills this much of its doorway */
#define DOOR_WIDTH 1.2f
#define DOOR_CLOSED 9
static float g_follow = FOLLOW;
/*
 * Config's other zoom, the PC client's (FFXiMain 0x1001f76e): L and the
 * C-stick change the lens instead, by its focal length, LENS_SPEED a
 * second. The camera keeps its distance (0x1001f968), so our character
 * grows with the world behind it. Only the client's lock-on camera moves
 * back as the lens narrows (0x100203c5), which ours does not.
 */
#define LENS_NORMAL 350.0f
#define LENS_WIDE 242.0f
#define LENS_CLOSE 900.0f
#define LENS_SPEED 360.0f
static int g_zoom_lens;
static float g_lens = LENS_NORMAL, g_lens_saved = LENS_NORMAL;
static int g_zoomed; /* L was held to zoom, so its letting go is not autorun */

static float follow(void)
{
	return g_zoom_lens ? FOLLOW : g_follow;
}

static float ground(float x, float y, float z);
static int lift_floor(float x, float y, float z, float *h);
static float ray(const float a[3], const float b[3]);
static int near_door(float x, float z);
static float g_flat;

/*
 * The circle pad walks the character the way the camera looks, the
 * C-stick (or ABXY) turns the camera around it, and the camera follows.
 * A step onto ground more than MAX_STEP up or down is not taken: a wall
 * or a cliff. The heading is LandSandBoat's: (cos h, -sin h) in x, z
 * (its worldAngle). Left and right take up's sign, as in move(): FFXI's
 * up is -y, which mirrors them.
 */
/*
 * A step to x, y, z, heading dx, dz, that the zone stops: a wall at
 * chest height within BODY of it (but by a door, which may be open), or
 * ground ahead steeper than stairs. Going down is the MAX_STEP's alone.
 */
static int shut_door(float x, float y, float z);

/*
 * The Mog House room asked for (g_zone.mog_room, 0 out of it), and the
 * one whose pack is read (0: the town's pack)
 */
static int g_pack_room, g_room_in;

/* in the Mog House with no pack of its room: the town's is not drawn */
static int town_hidden(void)
{
	return g_zone.in_mog_house && !g_room_in;
}

/* where a step was stopped, once a place: to find what stops us */
static void block_log(const char *why, float x, float z, int k, float rise)
{
	static float at[2];

	if (fabsf(x - at[0]) + fabsf(z - at[1]) < 2.0f)
		return;
	at[0] = x;
	at[1] = z;
	log_line("stopped (%s) at %.1f %.1f %.1f, %d ahead rise %.2f\n", why, x,
		 g_me[1], z, k, rise);
}

/*
 * A step at x, z onto ground h steeper than a floor is let on stairs
 * but not up or down a cliff. Both are steep in places, but stairs rise
 * no more than STAIR_SLOPE on the whole: the ground ahead of them is
 * looked at twice, STAIR_AHEAD and twice that further on.
 */
static int cliff(float x, float z, float dx, float dz, float h)
{
	float w = h;

	if (col_floor(x, g_me[1], z, STEP_UP, 0, &w) && fabsf(w - h) < 0.05f)
		return 0;
	for (int k = 1; k <= 2; ++k) {
		float d = k * STAIR_AHEAD, most = d * STAIR_SLOPE;

		if (!col_floor(x + dx * d, h, z + dz * d, most + 0.1f, 1, &w) ||
		    fabsf(w - h) > most) {
			block_log("cliff", x, z, k, (w - h) * g_up);
			return 1;
		}
	}
	return 0;
}

static int blocked(float x, float y, float z, float dx, float dz)
{
	float a[3] = { g_me[0], g_me[1] + CHEST * g_up, g_me[2] };
	float b[3] = { x + dx * BODY, y + CHEST * g_up, z + dz * BODY };

	if (town_hidden())
		return 0;
	/*
	 * the game's collision mesh: no floor within a step up is a wall
	 * or a cliff, and so is what the body meets at the knee or chest
	 */
	if (col_ready()) {
		float h, knee = KNEE * g_up;

		if (!col_floor(x, g_me[1], z, STEP_UP, 1, &h)) {
			block_log("no floor", x, z, 0, 0.0f);
			return 1;
		}
		if (shut_door(x, h, z) || cliff(x, z, dx, dz, h))
			return 1;
		a[1] = g_me[1] + knee;
		b[1] = h + knee;
		if (col_ray(a, b, 0) < 1.0f) {
			block_log("knee", x, z, 0, (h - g_me[1]) * g_up);
			return 1;
		}
		a[1] = g_me[1] + CHEST * g_up;
		b[1] = h + CHEST * g_up;
		if (col_ray(a, b, 0) < 1.0f) {
			block_log("chest", x, z, 0, (h - g_me[1]) * g_up);
			return 1;
		}
		return 0;
	}
	float rise =
		(ground(g_me[0] + dx * AHEAD, g_me[1], g_me[2] + dz * AHEAD) -
		 g_me[1]) *
		g_up;
	float far_rise;

	if (rise > 0.2f && g_flat < STEEPEST)
		return 1;
	far_rise = (ground(g_me[0] + dx * FAR_AHEAD, g_me[1],
			   g_me[2] + dz * FAR_AHEAD) -
		    g_me[1]) *
		   g_up;
	if (far_rise > CLIMB)
		return 1;
	(void)y;
	return !near_door(x, z) && ray(a, b) < 1.0f;
}

/* whether id is a player's, ours too */
static int is_player(u32 id)
{
	if (id == g_zone.login->character)
		return 1;
	for (int i = 0; i < XI_ENTITIES; ++i)
		if (g_zone.entity[i].seen && g_zone.entity[i].id == id)
			return g_zone.entity[i].is_player;
	return 0;
}

/* an entity of the zone's by id, our own place for us; NULL for none */
static const float *place_of(u32 id)
{
	if (id == g_zone.login->character)
		return g_me;
	for (int i = 0; i < XI_ENTITIES; ++i)
		if (g_zone.entity[i].seen && g_zone.entity[i].id == id)
			return g_zone.entity[i].pos;
	return NULL;
}

/*
 * While an event holds the camera, it shows us and who we talk to from
 * over our shoulder, looking between us; let go, it is behind us facing
 * them. Each turn the script asks for, as the heading LandSandBoat keeps.
 */
/*
 * A cutscene's camera (tools/cutscenes3ds.py's cut<n>.bin): its paths
 * one after another, each its ticks long, the camera through each
 * path's keys on a Catmull-Rom curve. CUT_TICKS a second.
 */
#define CUT_TICKS 60.0f
/*
 * bytes a key: eye, look (3 floats each) and when, then from
 * "XC3T0003" the focal length (a float)
 */
#define CUT_KEY 28
#define CUT_KEY3 32
/*
 * The field of view: the camera's own, and a cutscene's or the zoom
 * lens's from its focal length. The client takes half the screen's
 * height as LENS_HALF_HEIGHT (0x10015490).
 */
#define FOV_DEGREES 55.0f
#define LENS_HALF_HEIGHT 192.0f
static float g_fov = FOV_DEGREES;

static float lens_fov(float focal)
{
	return 2.0f * atanf(LENS_HALF_HEIGHT / focal) * 180.0f / 3.14159265f;
}

#define CUT_FADE 8 /* bytes: start, ticks (16 bits each), colour */
#define CUT_SOUND 8 /* bytes: start, 0 (16 bits each), the sound (32) */
static u8 *g_cut;
static const u8 *g_cut_paths; /* the schedule's, in g_cut */
static u32 g_cut_npaths;
static float g_cut_time;
static u32 g_cut_ticks; /* the schedule's paths' ticks in all */
static u32 g_cut_key = CUT_KEY; /* its keys' bytes, by the file's version */
static char g_cut_name[4]; /* the schedule's */
/* 1 from an event's first camera path to its end: the HUD is put away */
static int g_in_cutscene;

/*
 * The screen's fades (cut<n>.bin's, since "XC3T0002"): each takes the
 * picture's colour from where it is to its own over its ticks, 0x80 a
 * channel the picture as it is, 0 black, 0xFF white. FADES_KEPT wait
 * for their start, counted in ticks from their schedule's.
 */
#define FADES_KEPT 8
static struct {
	float start, ticks;
	u8 to[3];
} g_fades[FADES_KEPT];
static int g_nfades;
static float g_fade_time; /* ticks since the fades' schedule began */
/* the fade under way: from, to, its ticks and how far it has gone */
static float g_fade_from[3], g_fade_to[3], g_fade_len, g_fade_gone;
static float g_fade_now[3] = { 128.0f, 128.0f, 128.0f };
/*
 * The schedule's sounds (cut<n>.bin's, since "XC3T0004"), played when
 * the fades' clock reaches their start: SOUNDS_KEPT at the most
 */
#define SOUNDS_KEPT 16
static struct {
	float start;
	int number;
} g_cut_sound[SOUNDS_KEPT];
static int g_ncut_sounds;

/*
 * A camera schedule's fades and sounds replace those still waiting. One
 * with none, as a camera path's, leaves them: the event starts it right
 * after a fade. The other sets' (cut<n>.bin from CUT_SET) add to them.
 */
#define CUT_SET 1000
static void cut_sounds(const u8 *f, u32 n)
{
	if (!n)
		return;
	if (!g_nfades && !g_ncut_sounds)
		g_fade_time = 0.0f;
	for (u32 k = 0; k < n && g_ncut_sounds < SOUNDS_KEPT;
	     ++k, f += CUT_SOUND) {
		u16 start;
		u32 number;

		memcpy(&start, f, 2);
		memcpy(&number, f + 4, 4);
		g_cut_sound[g_ncut_sounds].start = g_fade_time + start;
		g_cut_sound[g_ncut_sounds++].number = (int)number;
	}
}

static void cut_fades(const u8 *f, u32 n)
{
	if (!n)
		return;
	if (!g_ncut_sounds)
		g_fade_time = 0.0f;
	g_nfades = 0;
	for (u32 k = 0; k < n && k < FADES_KEPT; ++k, f += CUT_FADE) {
		u16 start, ticks;

		memcpy(&start, f, 2);
		memcpy(&ticks, f + 2, 2);
		g_fades[k].start = g_fade_time + start;
		g_fades[k].ticks = ticks;
		memcpy(g_fades[k].to, f + 4, 3);
		g_nfades = (int)k + 1;
	}
}

/* starts a fade from the picture as it is now to the colour to, over ticks */
static void fade_to(const float to[3], float ticks, float gone)
{
	memcpy(g_fade_from, g_fade_now, sizeof(g_fade_from));
	memcpy(g_fade_to, to, sizeof(g_fade_to));
	g_fade_len = fmaxf(1.0f, ticks);
	g_fade_gone = gone;
}

/*
 * The fades due started, and the one under way stepped. Once the event
 * is over, a picture left faded comes back over FADE_BACK ticks.
 */
#define FADE_BACK 30.0f
static void effect(int number);

static void fade_step(float dt, int running)
{
	static const float as_is[3] = { 128.0f, 128.0f, 128.0f };

	g_fade_time += dt * CUT_TICKS;
	for (int k = 0; k < g_ncut_sounds;) {
		if (g_cut_sound[k].start > g_fade_time) {
			++k;
			continue;
		}
		effect(g_cut_sound[k].number);
		g_cut_sound[k] = g_cut_sound[--g_ncut_sounds];
	}
	for (int k = 0; k < g_nfades;) {
		float to[3];

		if (g_fades[k].start > g_fade_time) {
			++k;
			continue;
		}
		for (int c = 0; c < 3; ++c)
			to[c] = g_fades[k].to[c];
		fade_to(to, g_fades[k].ticks, g_fade_time - g_fades[k].start);
		g_fades[k] = g_fades[--g_nfades];
	}
	if (!running && g_nfades == 0 &&
	    memcmp(g_fade_to, as_is, sizeof(as_is)) && g_fade_len > 0.0f)
		fade_to(as_is, FADE_BACK, 0.0f);
	if (g_fade_len <= 0.0f)
		return;
	g_fade_gone += dt * CUT_TICKS;
	for (int c = 0; c < 3; ++c)
		g_fade_now[c] = g_fade_from[c] +
				(g_fade_to[c] - g_fade_from[c]) *
					fminf(1.0f, g_fade_gone / g_fade_len);
}

/*
 * The fade over the world, under the HUD's windows: darker than 0x80 a
 * black veil, lighter a white one, by the channels' mean
 */
static void fade_draw(void)
{
	float m = (g_fade_now[0] + g_fade_now[1] + g_fade_now[2]) / 3.0f;
	float a = m < 128.0f ? 1.0f - m / 128.0f : (m - 128.0f) / 127.0f;
	u32 rgb = m < 128.0f ? 0x00000000u : 0xFFFFFF00u;

	a = fminf(1.0f, fmaxf(0.0f, a));
	if (a > 0.004f)
		ui_fill(0.0f, 0.0f, (float)UI_TOP_W, (float)UI_H,
			rgb | (u32)(a * 255.0f));
}

static void rfx_play(int number, u32 caster, u32 id, const float *at,
		     int landing);

static void cut_start(int file, const char name[4])
{
	char path[64];
	size_t size = 0;
	u32 n, at = 12;
	int v2, v3, v4;
	u32 key_size;

	data_path(path, sizeof(path), "zones/cut%d.bin", file);
	u8 *cut = read_all(path, &size, 0);

	v4 = cut && size >= 12 && !memcmp(cut, "XC3T0004", 8);
	v3 = v4 || (cut && size >= 12 && !memcmp(cut, "XC3T0003", 8));
	v2 = v3 || (cut && size >= 12 && !memcmp(cut, "XC3T0002", 8));
	key_size = v3 ? CUT_KEY3 : CUT_KEY;
	if (!cut || size < 12 || (!v2 && memcmp(cut, "XC3T0001", 8))) {
		free(cut);
		if (file < CUT_SET)
			ev_cut_done(name);
		return;
	}
	memcpy(&n, cut + 8, 4);
	for (u32 i = 0; i < n && at + 8 <= size; ++i) {
		u32 paths, fades = 0, sounds = 0, first;
		u32 end = at + (v4 ? 16 : v2 ? 12 : 8);

		memcpy(&paths, cut + at + 4, 4);
		if (v2)
			memcpy(&fades, cut + at + 8, 4);
		if (v4)
			memcpy(&sounds, cut + at + 12, 4);
		first = end;
		for (u32 k = 0; k < paths && end + 4 <= size; ++k) {
			u16 keys;

			memcpy(&keys, cut + end + 2, 2);
			end += 4 + key_size * keys;
		}
		if (end + CUT_FADE * fades + CUT_SOUND * sounds > size)
			break;
		if (memcmp(cut + at, name, 4)) {
			at = end + CUT_FADE * fades + CUT_SOUND * sounds;
			continue;
		}
		log_line("cutscene %d %.4s: %lu paths, %lu fades, %lu sounds\n",
			 file, name, (unsigned long)paths, (unsigned long)fades,
			 (unsigned long)sounds);
		if (sounds && file < CUT_SET)
			g_ncut_sounds = 0;
		cut_fades(cut + end, fades);
		cut_sounds(cut + end + CUT_FADE * fades, sounds);
		/* only the camera's set has paths the viewer plays */
		if (file >= CUT_SET) {
			free(cut);
			return;
		}
		/* a schedule of fades alone leaves the camera's playing */
		if (!paths) {
			free(cut);
			ev_cut_done(name);
			return;
		}
		free(g_cut);
		g_cut = cut;
		g_cut_paths = cut + first;
		g_cut_npaths = paths;
		g_cut_time = 0.0f;
		g_cut_key = key_size;
		memcpy(g_cut_name, name, 4);
		g_in_cutscene = 1;
		g_cut_ticks = 0;
		for (u32 k = 0, at = first; k < paths; ++k) {
			u16 ticks, keys;

			memcpy(&ticks, cut + at, 2);
			memcpy(&keys, cut + at + 2, 2);
			g_cut_ticks += ticks;
			at += 4 + key_size * keys;
		}
		return;
	}
	free(cut);
	log_line("cutscene %d %.4s: not found\n", file, name);
	if (file < CUT_SET)
		ev_cut_done(name);
}

static float catmull(float p0, float p1, float p2, float p3, float t)
{
	return 0.5f * (2 * p1 + (p2 - p0) * t +
		       (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t +
		       (3 * p1 - p0 - 3 * p2 + p3) * t * t * t);
}

/* the camera where the cutscene is now; 0 when none plays */
static int cut_camera(float dt)
{
	const u8 *p = g_cut_paths;
	float t;

	if (!p)
		return 0;
	g_cut_time += dt * CUT_TICKS;
	t = g_cut_time;
	if (t > g_cut_ticks)
		ev_cut_done(g_cut_name);
	for (u32 k = 0; k < g_cut_npaths; ++k) {
		u16 ticks, keys;
		const float *key;
		float u, f[3], eye[3], look[3], n;
		int i = 0, kf = (int)(g_cut_key / 4);

		memcpy(&ticks, p, 2);
		memcpy(&keys, p + 2, 2);
		key = (const float *)(p + 4);
		/* the last path's end holds */
		if (t > ticks && k + 1 < g_cut_npaths) {
			t -= ticks;
			p += 4 + g_cut_key * keys;
			continue;
		}
		u = ticks ? fminf(1.0f, t / ticks) : 1.0f;
		while (i + 2 < keys && key[kf * (i + 1) + 6] <= u)
			++i;
		for (int c = 0; c < 6; ++c) {
			int a = i ? i - 1 : i, b = i + 1 < keys ? i + 1 : i;
			int d = b + 1 < keys ? b + 1 : b;
			float t0 = key[kf * i + 6], t1 = key[kf * b + 6];
			float w = t1 > t0 ? (u - t0) / (t1 - t0) : 0.0f;
			float v = catmull(key[kf * a + c], key[kf * i + c],
					  key[kf * b + c], key[kf * d + c],
					  fmaxf(0.0f, fminf(1.0f, w)));

			if (c < 3)
				eye[c] = v;
			else
				look[c - 3] = v;
			/* the focal length goes straight from key to key */
			if (c == 0 && kf > 7) {
				float f0 = key[kf * i + 7],
				      f1 = key[kf * b + 7];
				float focal =
					f0 +
					(f1 - f0) * fmaxf(0.0f, fminf(1.0f, w));

				if (focal > 1.0f)
					g_fov = lens_fov(focal);
			}
		}
		memcpy(g_pos, eye, sizeof(eye));
		for (int c = 0; c < 3; ++c)
			f[c] = look[c] - eye[c];
		n = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
		if (n > 1e-4f) {
			g_yaw = atan2f(f[0], f[2]);
			g_pitch = asinf(
				fmaxf(-1.0f, fminf(1.0f, f[1] / n * g_up)));
		}
		return 1;
	}
	return 0;
}

#define TALK_BACK 2.4f
#define TALK_SIDE 1.0f
#define TALK_HIGH 1.7f
static void step_dust(float dt, int running);
#define RESTING 33 /* our status while /heal rests us */
#define SYNTHESIZING 44
#define SITTING 47 /* /sit */
/* /sitchair: SITCHAIR plus the chair's number, up to CHAIRS of them */
#define SITCHAIR 63
#define CHAIRS 21
#define IN_CHAIR(s) ((s) >= SITCHAIR && (s) < SITCHAIR + CHAIRS)
#define ON_CHOCOBO 5
#define ON_MOUNT 85 /* any other mount, xi_entity's mount */
/* a rider's mount's own id for gear.c, apart from the server's ids */
#define MOUNT_ID(id) ((id) | 0x80000000u)

/* the statuses LandSandBoat's fishing goes through, old and new */
static int fishing(int status)
{
	return (status >= 38 && status <= 43) ||
	       (status >= 50 && status <= 53) || (status >= 56 && status <= 62);
}

static void keep_marks(int running);
static int g_self_walks; /* 1 while an event's script walks us */
static void mark_turned(u32 who, float yaw);
static int status_of(u32 id);

/*
 * The actors an event hid (ev_hide()), shown again when it ends, and
 * those it showed, drawn while it runs though the server hides them
 */
#define EVENT_HIDDEN 16
static u32 g_event_hidden[EVENT_HIDDEN], g_event_shown[EVENT_HIDDEN];
static int g_nevent_hidden, g_nevent_shown, g_self_hidden;

static int event_shown(u32 id)
{
	for (int k = 0; k < g_nevent_shown; ++k)
		if (g_event_shown[k] == id)
			return 1;
	return 0;
}

static void event_hides(int running)
{
	u32 who;
	int hidden;

	while (ev_hide(&who, &hidden)) {
		int k;

		log_line("%s %lu\n", hidden ? "hide" : "show",
			 (unsigned long)who);
		if (who == g_zone.login->character) {
			g_self_hidden = hidden;
			continue;
		}
		gear_hide(who, hidden);
		for (k = 0; k < g_nevent_hidden && g_event_hidden[k] != who;
		     ++k)
			;
		if (hidden && k == g_nevent_hidden && k < EVENT_HIDDEN)
			g_event_hidden[g_nevent_hidden++] = who;
		if (!hidden && !event_shown(who) &&
		    g_nevent_shown < EVENT_HIDDEN)
			g_event_shown[g_nevent_shown++] = who;
	}
	if (running)
		return;
	for (int k = 0; k < g_nevent_hidden; ++k)
		gear_hide(g_event_hidden[k], 0);
	g_nevent_hidden = g_nevent_shown = 0;
	g_self_hidden = 0;
}

float ev_actor_speed(uint32_t who)
{
	if (who == g_zone.login->character)
		return g_me_speed / 10.0f;
	for (int i = 0; i < XI_ENTITIES; ++i)
		if (g_zone.entity[i].seen && g_zone.entity[i].id == who)
			return g_zone.entity[i].speed / 10.0f;
	return 0.0f;
}

/* the Config page's loudness, music and effects */
static int g_music_level = 10, g_effect_level = 10; /* 0 to 10 */

/*
 * The doors a script opens or shuts (ev_door()) stay so while its event
 * runs, then go back to what the server says.
 */
#define EVENT_DOORS 8
static struct {
	u32 who;
	u8 status, was;
} g_event_door[EVENT_DOORS];
static int g_nevent_doors;

static struct xi_entity *entity_of(u32 id)
{
	for (int i = 0; i < XI_ENTITIES; ++i)
		if (g_zone.entity[i].seen && g_zone.entity[i].id == id)
			return &g_zone.entity[i];
	return NULL;
}

static void event_doors(int running)
{
	u32 who;
	int status;

	while (ev_door(&who, &status)) {
		struct xi_entity *e = entity_of(who);
		int k;

		for (k = 0; k < g_nevent_doors && g_event_door[k].who != who;
		     ++k)
			;
		if (!e || k == EVENT_DOORS)
			continue;
		if (k == g_nevent_doors) {
			++g_nevent_doors;
			g_event_door[k].who = who;
			g_event_door[k].was = e->status;
		}
		g_event_door[k].status = (u8)status;
	}
	for (int k = 0; k < g_nevent_doors; ++k) {
		struct xi_entity *e = entity_of(g_event_door[k].who);

		if (e)
			e->status = running ? g_event_door[k].status :
					      g_event_door[k].was;
	}
	if (!running)
		g_nevent_doors = 0;
}

/* a script's music and volume (0x5C, 0x5D), the volume until it ends */
/* actors wearing another look for the event, and what they wore */
#define EVENT_LOOKS 8
static struct {
	u32 who;
	u16 look[9], was[9];
	u8 race, was_race;
	float size; /* 0 as its model is */
	char name[17]; /* empty as it was */
} g_event_look[EVENT_LOOKS];
static int g_nevent_looks;
/* the zone an event's scene shows in place of ours, 0 when ours */
static int g_event_area;
static u64 g_event_area_at; /* when the scene's area was entered */
static u64 g_event_title_at; /* when the scene's title began, or 0 */
/* the area whose pack was not there, so it is not asked for each frame */
static int g_event_area_missing = -1;

/* the name an event gives an actor, or NULL */
static const char *event_name(u32 id)
{
	for (int k = 0; k < g_nevent_looks; ++k)
		if (g_event_look[k].who == id && g_event_look[k].name[0])
			return g_event_look[k].name;
	return NULL;
}

static void event_looks(int running)
{
	struct ev_wear l;

	while (ev_wear(&l)) {
		struct xi_entity *e = entity_of(l.who);
		int k = 0;

		while (k < g_nevent_looks && g_event_look[k].who != l.who)
			++k;
		if (!e || k == EVENT_LOOKS)
			continue;
		if (k == g_nevent_looks) {
			g_event_look[k].who = l.who;
			memcpy(g_event_look[k].look, e->look, sizeof(e->look));
			memcpy(g_event_look[k].was, e->look, sizeof(e->look));
			g_event_look[k].race = e->race;
			g_event_look[k].was_race = e->race;
			g_event_look[k].size = 0.0f;
			g_event_look[k].name[0] = 0;
			++g_nevent_looks;
		}
		if (l.slot == EV_WEAR_NAME)
			memcpy(g_event_look[k].name, l.name, sizeof(l.name));
		else if (l.slot == EV_WEAR_SIZE)
			g_event_look[k].size = (float)l.value / 100.0f;
		else if (l.slot == EV_WEAR_RACE)
			g_event_look[k].race = (u8)l.value;
		else
			g_event_look[k].look[l.slot] = (u16)l.value;
	}
	/* set each frame, as the server's updates put its own back */
	for (int k = 0; k < g_nevent_looks; ++k) {
		struct xi_entity *e = entity_of(g_event_look[k].who);

		if (!e)
			continue;
		memcpy(e->look,
		       running ? g_event_look[k].look : g_event_look[k].was,
		       sizeof(e->look));
		e->race = running ? g_event_look[k].race :
				    g_event_look[k].was_race;
		gear_size(g_event_look[k].who,
			  running ? g_event_look[k].size : 0.0f);
	}
	if (!running)
		g_nevent_looks = 0;
}

static void event_map(void);
static void scenery(u16 zone, const char *path, int ground);

/*
 * The map an event's scene is in, while it lasts. Our zone's collision
 * stays, as our character is still in it.
 */
static void event_area(void)
{
	char path[64];
	int want = ev_area();
	FILE *f;

	if (want == (int)g_zone.zone || g_room_in)
		want = 0;
	if (want == g_event_area || want == g_event_area_missing)
		return;
	data_path(path, sizeof(path), "zones/z%u.xz3",
		  want ? (u16)want : g_zone.zone);
	f = fopen(path, "rb");
	if (!f) {
		log_line("event: zone %d has no pack\n", want);
		g_event_area_missing = want;
		return;
	}
	fclose(f);
	g_event_area = want;
	g_event_area_at = osGetTime();
	g_event_title_at = 0;
	scenery(want ? (u16)want : g_zone.zone, path, 0);
}

static void event_music(void)
{
	static int at = -1;
	int slot, song, volume = ev_volume();

	while (ev_music(&slot, &song))
		if (slot >= 0 && slot < (int)ARRAY_SIZE(g_zone.music))
			g_zone.music[slot] = (u16)song;
	volume = volume > 127 ? 127 : volume;
	if (volume == at)
		return;
	at = volume;
	audio_volume(g_music_level / 10.0f *
			     (volume < 0 ? 1.0f : volume / 127.0f),
		     g_effect_level / 10.0f);
}

static void turn_actor(u32 who, float yaw)
{
	if (who == g_zone.login->character) {
		g_me_yaw = yaw;
		g_zone.yaw = yaw;
		return;
	}
	for (int i = 0; i < XI_ENTITIES; ++i)
		if (g_zone.entity[i].id == who)
			g_zone.entity[i].yaw = yaw;
	mark_turned(who, yaw);
}

static int event_camera(float dt)
{
	static int held;
	const float *npc = place_of(g_zone.event.npc);
	u32 who, at;
	float dx, dz, n;
	int file;
	char name[4];

	while (ev_cutscene(&file, name))
		cut_start(file, name);
	while (ev_cast(&who))
		xi_zone_entity(&g_zone, who);
	keep_marks(ev_state() != EV_OFF);
	event_hides(ev_state() != EV_OFF);
	event_doors(ev_state() != EV_OFF);
	event_music();
	event_looks(ev_state() != EV_OFF);
	event_map();
	event_area();
	{
		struct ev_magic c;

		while (ev_magic(&c))
			if (place_of(c.target))
				rfx_play(c.spell, c.caster, c.target,
					 place_of(c.target), 0);
	}
	while (ev_stop(&who))
		gear_still(who);
	fade_step(dt, ev_state() != EV_OFF);
	if (ev_state() == EV_OFF)
		g_in_cutscene = 0;
	if (ev_state() == EV_OFF && g_cut_paths) {
		g_cut_paths = NULL;
		held = 1;
	}

	{
		int emote, param;

		/* an actor's motion the script plays (0x63, 0x6E) */
		while (ev_emote(&who, &emote, &param)) {
			struct xi_emote m = { who, 0, (u16)emote, (u16)param,
					      2 };
			int motion = emote_motion(&m, status_of(who));

			if (motion >= 0)
				gear_play(who, motion);
		}
	}
	{
		u32 value;
		char name[4];

		/* an action the script plays on an actor (0x66, 0x2C) */
		while (ev_action(&who, &value, name)) {
			int motion;

			if (value & EV_SCENE_ACTION &&
			    !gear_has_action(value, name))
				continue;
			motion = gear_action(value, name);

			log_line("action %lu: %lu %.4s%s\n", (unsigned long)who,
				 (unsigned long)value, name,
				 motion >= 0 && gear_play(who, motion) ?
					 "" :
					 " (none)");
		}
	}
	{
		float yaw;

		while (ev_look(&who, &at, &yaw)) {
			if (at) {
				const float *a = place_of(who),
					    *b = place_of(at);

				if (!a || !b)
					continue;
				yaw = atan2f(-(b[2] - a[2]), b[0] - a[0]);
			}
			turn_actor(who, yaw);
		}
	}
	if (cut_camera(dt)) {
		held = 1;
		return 1;
	}
	if (!npc || g_zone.event.npc == g_zone.login->character) {
		held = 0;
		return 0;
	}
	dx = npc[0] - g_me[0];
	dz = npc[2] - g_me[2];
	n = sqrtf(dx * dx + dz * dz);
	if (n < 0.1f)
		return 0;
	dx /= n;
	dz /= n;
	if (!ev_camera_held()) {
		/* let go: behind us, looking their way */
		if (held)
			g_yaw = atan2f(dx, dz);
		held = 0;
		return 0;
	}
	held = 1;
	{
		float at3[3] = { (g_me[0] + npc[0]) / 2,
				 (g_me[1] + npc[1]) / 2 + CHEST * g_up,
				 (g_me[2] + npc[2]) / 2 };
		float f[3];

		g_pos[0] = g_me[0] - dx * TALK_BACK + dz * TALK_SIDE;
		g_pos[1] = g_me[1] + TALK_HIGH * g_up;
		g_pos[2] = g_me[2] - dz * TALK_BACK - dx * TALK_SIDE;
		for (int i = 0; i < 3; ++i)
			f[i] = at3[i] - g_pos[i];
		n = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
		g_yaw = atan2f(f[0], f[2]);
		g_pitch = asinf(fmaxf(-1.0f, fminf(1.0f, f[1] / n * g_up)));
	}
	return 1;
}

static void fish_try_cast(void);
static void say_long(const char *line);
static void chr_watch(void);

/*
 * The game's L3 and R3, as buttons over the Main tab's log: L3 locks the
 * camera and us on the target (with none, rests, as /heal), R3 looks
 * from our own eyes (EYE high) and back
 */
#define EYE 1.5f
static int g_lock, g_first;
/*
 * the battle camera (Config). Pulls back: while we fight, the camera
 * eases back BATTLE_PULL further, BATTLE_EASE a second, to show us and
 * the foe. Game: as the PC client, it keeps its distance and turns
 * BATTLE_TURN radians a second until it is behind us facing the foe.
 */
#define BATTLE_PULL 3.0f
#define BATTLE_EASE 2.0f
#define BATTLE_TURN 1.5f
#define BATTLE_OFF 0
#define BATTLE_BACK 1
#define BATTLE_GAME 2
static int g_battle_cam = 1;
static float g_pull;

/*
 * /follow's one followed (an entity, -1 for none): walk() turns the
 * stick toward it, and we stand within FOLLOW_NEAR of it
 */
#define FOLLOW_NEAR 2.5f
static int g_follow_i = -1;
static u32 g_follow_id;

/* the stick that walks toward the one followed; 0 when it is gone */
static int follow_stick(circlePosition *cp)
{
	const struct xi_entity *e = &g_zone.entity[g_follow_i];
	float dx, dz, d;

	if (!e->seen || e->id != g_follow_id)
		return 0;
	dx = e->pos[0] - g_me[0];
	dz = e->pos[2] - g_me[2];
	d = sqrtf(dx * dx + dz * dz);
	cp->dx = cp->dy = 0;
	if (d < FOLLOW_NEAR)
		return 1;
	/* walk() turns the stick by the camera's yaw: this turns it back */
	cp->dx = (s16)(150.0f * (dx * cosf(g_yaw) - dz * sinf(g_yaw)) / d);
	cp->dy = (s16)(150.0f * (dx * sinf(g_yaw) + dz * cosf(g_yaw)) / d);
	return 1;
}

static void walk(float dt)
{
	/* a cutscene's camera sets its own, for this frame */
	g_fov = FOV_DEGREES;
	if (event_camera(dt)) {
		/* the stick is not read here: only the script moves us */
		g_me_moving = g_self_walks;
		gear_hide(g_zone.login->character, g_self_hidden);
		return;
	}
	gear_hide(g_zone.login->character, g_first);
	gear_self(g_zone.login->character);
	if (g_zoom_lens)
		g_fov = lens_fov(g_lens);
	circlePosition cp, cs;
	float f[3], look = 1.6f * dt;

	hidCircleRead(&cp);
	cstick_read(&cs);
	if (keys_held() & KEY_L) {
		if (abs(cs.dy) > 15 && g_zoom_lens) {
			g_lens += LENS_SPEED * dt * cs.dy / 150.0f;
			g_lens = fmaxf(LENS_WIDE, fminf(LENS_CLOSE, g_lens));
			g_zoomed = 1;
		} else if (abs(cs.dy) > 15) {
			g_follow -= 6.0f * dt * cs.dy / 150.0f;
			g_follow = fmaxf(NEAREST, fminf(FARTHEST, g_follow));
			g_zoomed = 1;
		}
	} else {
		float was = g_pitch;

		if (abs(cs.dx) > 15)
			g_yaw += look * cs.dx / 150.0f;
		if (abs(cs.dy) > 15)
			g_pitch += look * cs.dy / 150.0f;
		g_pitch = fmaxf(-1.2f, fminf(1.2f, g_pitch));
		/*
		 * looking up lowers the camera: into the ground, it stops
		 * there. Looking down lifts it, so that is always let.
		 */
		forward(f);
		if (g_pitch > was && !g_first) {
			float y = g_me[1] - follow() * f[1] + CHEST * g_up;
			float h = ground(g_me[0] - follow() * f[0], g_me[1],
					 g_me[2] - follow() * f[2]);

			if ((y - h) * g_up < CLEAR)
				g_pitch = was;
		}
	}
	g_pitch = fmaxf(-1.2f, fminf(1.2f, g_pitch));
	/* /follow, until the stick is pushed or the one followed goes */
	if (g_follow_i >= 0 &&
	    (abs(cp.dx) > 15 || abs(cp.dy) > 15 || !follow_stick(&cp)))
		g_follow_i = -1;
	/* autorun: straight ahead, until the stick is pushed */
	if (g_autorun && (abs(cp.dx) > 15 || abs(cp.dy) > 15))
		g_autorun = 0;
	else if (g_autorun)
		cp.dy = 150;
	/* running while the stick is pushed, standing when let go */
	g_me_moving = !we_are_dead() && (abs(cp.dx) > 15 || abs(cp.dy) > 15);
	/*
	 * moving while logging out cancels it: standing up (below) ends
	 * the rest the server logs us out from, as the game's stick does
	 */
	if (g_me_moving && g_logout_ms) {
		g_logout_ms = 0;
		g_join_next = 0;
		say_long("Logout cancelled.");
		log_line("logout cancelled\n");
	}
	/*
	 * resting (33, /heal or logging out): moving stands us up, as the
	 * game's stick does, and we wait out the getting up
	 */
	{
		const struct xi_entity *self =
			g_zone.self_index < XI_ENTITIES ?
				&g_zone.entity[g_zone.self_index] :
				NULL;

		if (g_me_moving && self && self->status == RESTING &&
		    !g_rising && osGetTime() - g_stood_ms > STAND_WAIT_MS) {
			gear_play(g_zone.login->character, GEAR_LOGOUT_END);
			xi_zone_stand(&g_zone);
			g_rising = 1;
			g_stood_ms = osGetTime();
			log_line("resting: asked to stand\n");
		}
	}
	if (g_rising && gear_busy(g_zone.login->character))
		g_me_moving = 0;
	else if (g_rising)
		g_rising = 0;
	step_dust(dt, g_me_moving && !g_zone.in_mog_house);
	if (g_me_moving) {
		float dx = cp.dx / 150.0f, dy = cp.dy / 150.0f;
		float vx = sinf(g_yaw) * dy + cosf(g_yaw) * dx;
		float vz = cosf(g_yaw) * dy - sinf(g_yaw) * dx;
		float n = sqrtf(vx * vx + vz * vz), step, x, z, y;

		step = units_a_second(g_me_speed) * dt *
		       fminf(1.0f, sqrtf(dx * dx + dy * dy));
		x = g_me[0] + vx / n * step;
		z = g_me[2] + vz / n * step;
		y = ground(x, g_me[1], z);
		if (!lift_floor(x, g_me[1], z, &y) && col_ready())
			col_floor(x, g_me[1], z, STEP_UP, 1, &y);
		if (fabsf(y - g_me[1]) <= MAX_STEP &&
		    !blocked(x, y, z, vx / n, vz / n)) {
			g_me[0] = x;
			g_me[1] = y;
			g_me[2] = z;
		}
		g_me_yaw = atan2f(-vz, vx);
		memcpy(g_zone.pos, g_me, sizeof(g_me));
		g_zone.yaw = g_me_yaw;
	} else if (g_engaged && g_target >= 0) {
		/* facing what we fight: the server hits only what we face */
		const float *t = g_zone.entity[g_target].pos;

		g_me_yaw = atan2f(-(t[2] - g_me[2]), t[0] - g_me[0]);
		g_zone.yaw = g_me_yaw;
	}
	if (g_lock && (g_target < 0 || !g_zone.entity[g_target].seen))
		g_lock = 0;
	if (g_lock) {
		/* the camera behind us looking at it, and we face it */
		const float *t = g_zone.entity[g_target].pos;
		float dx = t[0] - g_me[0], dz = t[2] - g_me[2];

		if (dx * dx + dz * dz > 0.01f) {
			g_yaw = atan2f(dx, dz);
			if (!g_me_moving) {
				g_me_yaw = atan2f(-dz, dx);
				g_zone.yaw = g_me_yaw;
			}
		}
	} else if (g_battle_cam == BATTLE_GAME && g_engaged && g_target >= 0) {
		const float *t = g_zone.entity[g_target].pos;
		float dx = t[0] - g_me[0], dz = t[2] - g_me[2];

		if (dx * dx + dz * dz > 0.01f) {
			float d = remainderf(atan2f(dx, dz) - g_yaw, 2 * M_PI);
			float step = BATTLE_TURN * dt;

			g_yaw += fmaxf(-step, fminf(step, d));
		}
	}
	if (g_first) {
		g_pos[0] = g_me[0];
		g_pos[1] = g_me[1] + EYE * g_up;
		g_pos[2] = g_me[2];
		return;
	}
	{
		float want = g_battle_cam == BATTLE_BACK && g_engaged ?
				     BATTLE_PULL :
				     0.0f;
		float ease = BATTLE_EASE * dt;

		g_pull = g_pull < want ? fminf(want, g_pull + ease) :
					 fmaxf(want, g_pull - ease);
	}
	/* the camera behind, looking at the character's chest */
	forward(f);
	for (int i = 0; i < 3; ++i)
		g_pos[i] = g_me[i] - (follow() + g_pull) * f[i];
	g_pos[1] += CHEST * g_up;
	/* in front of what stands between it and us */
	{
		float chest[3] = { g_me[0], g_me[1] + CHEST * g_up, g_me[2] };
		float k = col_ready() ? col_ray(chest, g_pos, 1) :
					ray(chest, g_pos);

		if (k < 1.0f) {
			k = fmaxf(0.1f, k * (follow() + g_pull) - CLEAR) /
			    (follow() + g_pull);
			for (int i = 0; i < 3; ++i)
				g_pos[i] = chest[i] + (g_pos[i] - chest[i]) * k;
		}
	}
	/* never under the ground it is over */
	{
		float h = ground(g_pos[0], g_me[1], g_pos[2]);

		if ((g_pos[1] - h) * g_up < CLEAR)
			g_pos[1] = h + CLEAR * g_up;
	}
}

/* a cell's box against the frustum, in clip space; 1 if it may be seen */
static int visible(const C3D_Mtx *vp, const struct pack_cell *c)
{
	int out[5] = { 0 };

	for (int k = 0; k < 8; ++k) {
		C3D_FVec p = FVec4_New(k & 1 ? c->hi[0] : c->lo[0],
				       k & 2 ? c->hi[1] : c->lo[1],
				       k & 4 ? c->hi[2] : c->lo[2], 1.0f);
		C3D_FVec q = Mtx_MultiplyFVec4(vp, p);

		out[0] += q.x < -q.w;
		out[1] += q.x > q.w;
		out[2] += q.y < -q.w;
		out[3] += q.y > q.w;
		out[4] += q.w < 0.0f; /* behind the eye; far is box_distance */
	}
	for (int i = 0; i < 5; ++i)
		if (out[i] == 8)
			return 0;
	return 1;
}

static float box_distance(const struct pack_cell *c)
{
	float d2 = 0.0f;

	for (int i = 0; i < 3; ++i) {
		float v = g_pos[i] < c->lo[i] ? c->lo[i] - g_pos[i] :
			  g_pos[i] > c->hi[i] ? g_pos[i] - c->hi[i] :
						0.0f;
		d2 += v * v;
	}
	return sqrtf(d2);
}

/* where the pack's geometry would start in memory, for cell i's batches */
static const u8 *cell_base(u32 i)
{
	return g_geo[i].mem - g_geo[i].lo;
}

/* the nearest cells not read yet, for the reader, nearest first */
static void stream_cells(void)
{
	u32 want[ASK_MAX];
	int n = 0;

	++g_frame;
	for (u32 i = 0; i < g_head->ncell; ++i) {
		struct cell_geo *c = &g_geo[i];
		int k;

		c->d = box_distance(&g_cells[i]);
		if (state_of(c) != GEO_OUT ||
		    c->d > fminf(g_far + PRELOAD, g_cell_cap))
			continue;
		for (k = n; k > 0 && g_geo[want[k - 1]].d > c->d; --k)
			if (k < ASK_MAX)
				want[k] = want[k - 1];
		if (k < ASK_MAX) {
			want[k] = i;
			n += n < ASK_MAX;
		}
	}
	for (int k = 0; k < n && ask(want[k]); ++k)
		;
}

/*
 * The cells around x, z read before going on, at most 3 s: the ground
 * under a character placed there is in them
 */
static void read_near(float x, float z)
{
	u64 until = osGetTime() + 3000;
	int waiting = 1;

	while (waiting && osGetTime() < until) {
		waiting = 0;
		for (u32 i = 0; i < g_head->ncell; ++i) {
			const struct pack_cell *c = &g_cells[i];
			struct cell_geo *g = &g_geo[i];

			if (x < c->lo[0] - NEAR_CELLS ||
			    x > c->hi[0] + NEAR_CELLS ||
			    z < c->lo[2] - NEAR_CELLS ||
			    z > c->hi[2] + NEAR_CELLS)
				continue;
			g->d = 0.0f;
			if (state_of(g) == GEO_OUT)
				ask(i);
			if (state_of(g) == GEO_OUT || state_of(g) == GEO_ASKED)
				waiting = 1;
		}
		if (waiting)
			svcSleepThread(5000000);
	}
}

/*
 * Where the zone's cells are drawn from, or NULL. The GPU works in 24-bit
 * floats. A cell drawn through a matrix of its own rounds apart from its
 * neighbour by a fraction of a pixel, and the sky shows through the
 * seam as flickering dots. So the cells share one matrix, moved to the
 * anchor, and the shader adds each cell's origin (less the anchor). The
 * pack puts every cell's vertices on one grid, so within 2^17 grid steps
 * of the anchor (128 units for a step of 1/1024) the sum is exact, and
 * neighbours meet on the same pixel.
 */
static const float *g_anchor;
#define ANCHOR_STEP 16.0f

/*
 * The light on the zone while its cells and doors are drawn (area_light):
 * toward it, and its share of the brightness, 0 for none
 */
static float g_area_to[3], g_area_share;

/*
 * The shader's light, for a piece turned about the up axis. As the game
 * lights a zone: the ambient light, which every face has, and the sun's
 * by how much a face looks at it. Between them they keep the brightness
 * the zone's tint gives (tools/sky3ds.py counts half the sun's).
 */
static void area_turn(float turn)
{
	float s = sinf(turn), c = cosf(turn), k = 2.0f * g_area_share;
	float x = g_area_to[0] * c - g_area_to[2] * s;
	float z = g_area_to[0] * s + g_area_to[2] * c;
	float up = -g_area_to[1];

	C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_side, k * x / 63.0f, k * z / 63.0f,
		      0.0f, 0.0f);
	C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_high, 2.0f * k * up, -k * up,
		      1.0f - g_area_share, 0.0f);
}

/* whether the vertices drawn next are lit by it */
static void area_lit(int on)
{
	static int lit;

	if (on != lit)
		C3D_BoolUnifSet(GPU_VERTEX_SHADER, g_u_lit, on);
	lit = on;
}

/* geo: where the pack's geometry would start, for the batch's cell */
/* a batch with its own texture (NULL for none) */
static void draw_with(const struct pack_batch *b, const u8 *geo,
		      const C3D_Mtx *view, C3D_Tex *tex, u32 *tris)
{
	C3D_BufInfo *buf = C3D_GetBufInfo();
	int textured = tex && tex->data;
	GPU_TEXTURE_WRAP_PARAM wrap = b->flags & B_CLAMP ? GPU_CLAMP_TO_EDGE :
							   GPU_REPEAT;
	C3D_Mtx mv = *view;

	/*
	 * blended ground a share of its distance nearer the eye, which
	 * moves it on no pixel: seen low along the ground, the bias alone
	 * is too little for it
	 */
	if (b->flags & B_ALPHA4X) {
		C3D_Mtx pulled;

		Mtx_Identity(&pulled);
		Mtx_Scale(&pulled, GROUND_PULL, GROUND_PULL, GROUND_PULL);
		Mtx_Multiply(&mv, &pulled, view);
	}
	if (g_anchor) {
		Mtx_Translate(&mv, g_anchor[0], g_anchor[1], g_anchor[2], true);
		C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_place,
			      b->org[0] - g_anchor[0], b->org[1] - g_anchor[1],
			      b->org[2] - g_anchor[2], b->scale);
	} else {
		Mtx_Translate(&mv, b->org[0], b->org[1], b->org[2], true);
		Mtx_Scale(&mv, b->scale, b->scale, b->scale);
		C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_place, 0, 0, 0, 1);
	}
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_view, &mv);
	C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_uv, b->uvs[0], b->uvs[1],
		      b->uvo[0], b->uvo[1]);
	if (textured) {
		C3D_TexSetWrap(tex, wrap, wrap);
		C3D_TexBind(0, tex);
	}
	int mode = !textured		? COMB_PLAIN :
		   b->flags & B_ALPHA4X ? COMB_ALPHA4X :
		   b->flags & B_ALPHA2X ? COMB_ALPHA2X :
		   b->flags & B_VALPHA	? COMB_VALPHA :
					  COMB_TEXTURE;

	if (mode != g_comb) {
		set_combiner(mode);
		g_comb = mode;
	}
	/* the sea has no texture */
	area_lit(g_area_share > 0.0f && textured && b->flags & B_NORMALS);
	C3D_AlphaTest(b->flags & B_ATEST ? true : false, GPU_GREATER, 0x60);
	BufInfo_Init(buf);
	BufInfo_Add(buf, geo + b->voff, VERTEX, 4, 0x2130);
	C3D_DrawElements(GPU_TRIANGLES, b->indices, C3D_UNSIGNED_SHORT,
			 geo + b->ioff);
	*tris += b->indices / 3;
}

static void draw_batch(const struct pack_batch *b, const u8 *geo,
		       const C3D_Mtx *view, u32 *tris)
{
	draw_with(b, geo, view, b->tex < g_head->ntex ? &g_tex[b->tex] : NULL,
		  tris);
}

/*
 * The zone's flocks (tools/effects3ds.py's <zone>.fx): a mesh, its
 * texture and the routes it flies. FLOCK_BIRDS fly each route, apart,
 * FLOCK_SPEED units a second, round from its end to its start, facing
 * the way they go (the mesh's +x).
 */
#define FLOCKS 4
#define FLOCK_ROUTES 8
#define FLOCK_BIRDS 3
#define FLOCK_SPEED 6.0f
static struct flock {
	C3D_Tex tex;
	struct pack_batch batch;
	u8 *geo;
	u32 nroutes, npoints[FLOCK_ROUTES];
	const float *route[FLOCK_ROUTES];
	float length[FLOCK_ROUTES];
} g_flock[FLOCKS];
static u32 g_nflocks;
static u8 *g_fx;
static size_t g_fx_size;
static float g_fx_time;

static void free_flocks(void)
{
	for (u32 i = 0; i < g_nflocks; ++i) {
		C3D_TexDelete(&g_flock[i].tex);
		linearFree(g_flock[i].geo);
	}
	memset(g_flock, 0, sizeof(g_flock));
	g_nflocks = 0;
	free(g_fx);
	g_fx = NULL;
}

static int load_flocks(int zone)
{
	char path[64];
	size_t at = 12;
	u32 n;

	free_flocks();
	data_path(path, sizeof(path), "zones/%d.fx", zone);
	g_fx = read_all(path, &g_fx_size, 0);
	if (!g_fx || g_fx_size < 12 || memcmp(g_fx, "XF3X0001", 8))
		return 0;
	memcpy(&n, g_fx + 8, 4);
	for (u32 i = 0; i < n && i < FLOCKS; ++i) {
		struct flock *f = &g_flock[g_nflocks];
		u32 t[5], b[2], vb, ib;
		float q[8];
		bool ok;

		if (at + 20 > g_fx_size)
			break;
		memcpy(t, g_fx + at, 20);
		at += 20;
		if (at + t[4] + 40 > g_fx_size)
			break;
		ok = t[3] > 1 ?
			     C3D_TexInitMipmap(&f->tex, t[1], t[2],
					       t[0] ? GPU_RGBA4 : GPU_RGB565) :
			     C3D_TexInit(&f->tex, t[1], t[2],
					 t[0] ? GPU_RGBA4 : GPU_RGB565);
		if (ok) {
			u32 room = C3D_TexCalcTotalSize(f->tex.size,
							f->tex.maxLevel);

			memcpy(f->tex.data, g_fx + at,
			       t[4] < room ? t[4] : room);
			C3D_TexFlush(&f->tex);
			C3D_TexSetFilter(&f->tex, GPU_LINEAR, GPU_LINEAR);
		}
		at += t[4];
		memcpy(b, g_fx + at, 8);
		memcpy(q, g_fx + at + 8, 32);
		at += 40;
		vb = 16 * b[0];
		ib = 2 * b[1];
		if (at + vb + ib > g_fx_size)
			break;
		f->geo = linearAlloc(vb + ib);
		if (!f->geo)
			break;
		memcpy(f->geo, g_fx + at, vb + ib);
		at += vb + ib + ((4 - ib % 4) % 4);
		f->batch.flags = B_ATEST;
		f->batch.verts = b[0];
		f->batch.indices = b[1];
		f->batch.voff = 0;
		f->batch.ioff = vb;
		memcpy(f->batch.org, q, sizeof(q));
		memcpy(&f->nroutes, g_fx + at, 4);
		at += 4;
		if (f->nroutes > FLOCK_ROUTES)
			f->nroutes = FLOCK_ROUTES;
		for (u32 r = 0; r < f->nroutes && at + 4 <= g_fx_size; ++r) {
			const float *p;

			memcpy(&f->npoints[r], g_fx + at, 4);
			at += 4;
			p = (const float *)(g_fx + at);
			f->route[r] = p;
			at += 12 * f->npoints[r];
			for (u32 k = 0; k < f->npoints[r]; ++k) {
				const float *a = p + 3 * k;
				const float *c =
					p + 3 * ((k + 1) % f->npoints[r]);
				float dx = c[0] - a[0], dy = c[1] - a[1];
				float dz = c[2] - a[2];

				f->length[r] +=
					sqrtf(dx * dx + dy * dy + dz * dz);
			}
		}
		++g_nflocks;
	}
	return g_nflocks > 0;
}

/*
 * Rings on water we run through (tools/effects3ds.py's dust.bin): as the
 * game's generator for water makes them, a square of the ring sprite flat
 * at our feet, growing DUST_GROW a tick from nothing, spinning up to
 * DUST_SPIN a tick either way and kept DUST_LIFE ticks (60 a second),
 * faded by the file's curve (0.5 is opaque). One every DUST_EVERY seconds
 * we run. Each has two squares of its own in linear memory, one drawn
 * while the other is written. Other ground has effects of its own in the
 * game, which are not drawn.
 */
#define DUSTS 24
#define DUST_LIFE 72.0f
#define DUST_GROW 0.008f
#define DUST_SPIN 0.0035f
#define DUST_EVERY 0.3f
#define DUST_SIDE 0.15f
#define DUST_ABOVE 0.04f
#define DUST_CURVE 8
#define QUAD_BYTES 80 /* 4 vertices of 16 bytes, 6 indices */
static C3D_Tex g_dust_tex;
static float g_dust_curve[DUST_CURVE][2];
static int g_dust_points, g_dust_ready;
static struct dust {
	float at[3], age, angle, spin;
	int live;
	u8 *geo; /* two squares */
} g_dust[DUSTS];
static float g_dust_wait;
static int g_dust_side;

static void load_dust(void)
{
	size_t size = 0;
	u8 *d = read_all(DATA_FILE("dust.bin"), &size, 0);
	u32 t[5], n;
	bool ok;

	if (!d || size < 28 || memcmp(d, "XD3D0001", 8)) {
		free(d);
		return;
	}
	memcpy(t, d + 8, 20);
	if (28 + (size_t)t[4] + 4 > size) {
		free(d);
		return;
	}
	ok = t[3] > 1 ? C3D_TexInitMipmap(&g_dust_tex, t[1], t[2],
					  t[0] ? GPU_RGBA4 : GPU_RGB565) :
			C3D_TexInit(&g_dust_tex, t[1], t[2],
				    t[0] ? GPU_RGBA4 : GPU_RGB565);
	if (ok) {
		u32 room = C3D_TexCalcTotalSize(g_dust_tex.size,
						g_dust_tex.maxLevel);

		memcpy(g_dust_tex.data, d + 28, t[4] < room ? t[4] : room);
		C3D_TexFlush(&g_dust_tex);
		C3D_TexSetFilter(&g_dust_tex, GPU_LINEAR, GPU_LINEAR);
		C3D_TexSetWrap(&g_dust_tex, GPU_CLAMP_TO_EDGE,
			       GPU_CLAMP_TO_EDGE);
	}
	memcpy(&n, d + 28 + t[4], 4);
	for (u32 k = 0;
	     k < n && k < DUST_CURVE && 28 + t[4] + 4 + 8 * (k + 1) <= size;
	     ++k)
		memcpy(g_dust_curve[k], d + 28 + t[4] + 4 + 8 * k, 8);
	g_dust_points = n < DUST_CURVE ? (int)n : DUST_CURVE;
	free(d);
	for (int i = 0; ok && i < DUSTS; ++i) {
		g_dust[i].geo = linearAlloc(2 * QUAD_BYTES);
		if (!g_dust[i].geo)
			ok = false;
	}
	g_dust_ready = ok;
}

/* how opaque, 0 to 1, a dust is part of the way through its life */
static float dust_alpha(float part)
{
	for (int k = 0; k + 1 < g_dust_points; ++k) {
		float t0 = g_dust_curve[k][0], t1 = g_dust_curve[k + 1][0];

		if (part <= t1) {
			float w = t1 > t0 ? (part - t0) / (t1 - t0) : 0.0f;
			float v = g_dust_curve[k][1] + (g_dust_curve[k + 1][1] -
							g_dust_curve[k][1]) *
							       w;

			return fminf(1.0f, fmaxf(0.0f, 2.0f * v));
		}
	}
	return 0.0f;
}

/* whether the floor under our feet is in water */
static int in_water(void)
{
	int kind = col_surface(g_me[0], g_me[1] + STEP_UP * g_up, g_me[2]);

	return kind == COL_SHALLOW || kind == COL_WATER;
}

/* a ring at our feet now and then while we run in water */
static void step_dust(float dt, int running)
{
	float side, c = cosf(g_me_yaw), s = sinf(g_me_yaw);

	if (!g_dust_ready || !running) {
		g_dust_wait = 0.0f;
		return;
	}
	g_dust_wait -= dt;
	if (g_dust_wait > 0.0f)
		return;
	g_dust_wait = DUST_EVERY;
	if (!in_water())
		return;
	g_dust_side = !g_dust_side;
	side = g_dust_side ? DUST_SIDE : -DUST_SIDE;
	for (int i = 0; i < DUSTS; ++i) {
		struct dust *p = &g_dust[i];

		if (p->live)
			continue;
		/* heading (cos h, -sin h): its side is (sin h, cos h) */
		p->at[0] = g_me[0] + s * side;
		p->at[1] = g_me[1] + DUST_ABOVE * g_up;
		p->at[2] = g_me[2] + c * side;
		p->age = 0.0f;
		p->angle = (float)(rand() % 628) / 100.0f;
		p->spin = DUST_SPIN * ((float)(rand() % 201) / 100.0f - 1.0f);
		p->live = 1;
		break;
	}
}

static void draw_dust(const C3D_Mtx *view, u32 *tris)
{
	static u32 frame;
	struct pack_batch b = {
		.flags = B_VALPHA,
		.verts = 4,
		.indices = 6,
		.voff = 0,
		.ioff = 64,
		.scale = 0.5f / 32767.0f,
		.uvs = { 0.5f / 32767.0f, 0.5f / 32767.0f },
		.uvo = { 0.5f, 0.5f },
	};
	static const s16 corner[4][2] = {
		{ -32767, -32767 },
		{ 32767, -32767 },
		{ 32767, 32767 },
		{ -32767, 32767 },
	};
	static const u16 index[6] = { 0, 1, 2, 0, 2, 3 };

	if (!g_dust_ready)
		return;
	++frame;
	for (int i = 0; i < DUSTS; ++i) {
		struct dust *p = &g_dust[i];
		u8 *q = p->geo + (frame & 1) * QUAD_BYTES;
		float ticks = g_dt * 60.0f, size;
		u8 alpha;
		C3D_Mtx mv = *view;

		if (!p->live)
			continue;
		p->age += ticks;
		p->angle += p->spin * ticks;
		if (p->age >= DUST_LIFE) {
			p->live = 0;
			continue;
		}
		alpha = (u8)(255.0f * dust_alpha(p->age / DUST_LIFE));
		for (int v = 0; v < 4; ++v) {
			s16 *w = (s16 *)(q + 16 * v);

			w[0] = corner[v][0];
			w[1] = 0;
			w[2] = corner[v][1];
			w[3] = 0;
			w[4] = corner[v][0];
			w[5] = corner[v][1];
			q[16 * v + 12] = q[16 * v + 13] = q[16 * v + 14] = 0x80;
			q[16 * v + 15] = alpha;
		}
		memcpy(q + 64, index, sizeof(index));
		GSPGPU_FlushDataCache(q, QUAD_BYTES);
		size = DUST_GROW * p->age;
		Mtx_Translate(&mv, p->at[0], p->at[1], p->at[2], true);
		Mtx_RotateY(&mv, p->angle, true);
		Mtx_Scale(&mv, size, 1.0f, size);
		draw_with(&b, q, &mv, &g_dust_tex, tris);
	}
}

/*
 * Spell effects (tools/spells3ds.py's spells/<n>.sfx): a spell's
 * schedule flattened to generator runs; each run makes particles (once
 * at its start, or one every so many ticks), each a sprite that moves,
 * grows, spins and fades by its generator's numbers and curve, drawn
 * adding its light. FX_SPELLS spells' files kept, FX_PLAYS playing.
 */
#define FX_SPELLS 4
#define SPELL_EFFECTS 0 /* simulated from the files: not yet faithful */
#define FX_PLAYS 4
#define FX_PARTICLES 128
#define FX_SPRITES 12
#define FX_CURVES 24
#define FX_GENS 32
#define FX_RUNS 64
struct fx_sprite {
	char name[4];
	C3D_Tex tex;
	struct pack_batch b;
	u8 *geo;
};
struct fx_curve {
	char name[4];
	u32 n;
	const float *p;
};
struct fx_gen {
	char name[4];
	int sprite, curve;
	float life, every;
	float offset[3], vel[3], acc[3], turn[3], spin[3], size[3], grow[3];
	u32 colour;
};
struct fx_run {
	float start, ticks;
	int gen;
};
static struct fx_spell {
	int number;
	u32 used;
	u8 *file;
	u32 nsprites, ncurves, ngens, nruns;
	struct fx_sprite sprite[FX_SPRITES];
	struct fx_curve curve[FX_CURVES];
	struct fx_gen gen[FX_GENS];
	struct fx_run run[FX_RUNS];
} g_fx_spell[FX_SPELLS];
static struct fx_play {
	struct fx_spell *s;
	float at[3], t, end, next[FX_RUNS];
} g_fx_play[FX_PLAYS];
static struct fx_particle {
	struct fx_spell *s;
	int gen;
	float pos[3], vel[3], turn[3], size[3], age;
} g_fx_part[FX_PARTICLES];
static u32 g_fx_tick;

/*
 * What a spell let go held for the GPU: freed FX_GPU_FRAMES frames on,
 * when no frame being drawn can use it
 */
#define FX_GPU_FRAMES 3
/*
 * room for all that every effect kept holds, let go at once (checked
 * by RFX_GRAVES): one with no grave would never be freed
 */
#define FX_GRAVES 640
static struct fx_grave {
	C3D_Tex tex;
	u8 *geo;
	u32 frame;
	int used;
} g_fx_grave[FX_GRAVES];
static u32 g_fx_frame;

static void fx_bury(C3D_Tex *tex, u8 *geo)
{
	for (int i = 0; i < FX_GRAVES; ++i)
		if (!g_fx_grave[i].used) {
			g_fx_grave[i].tex = *tex;
			g_fx_grave[i].geo = geo;
			g_fx_grave[i].frame = g_fx_frame;
			g_fx_grave[i].used = 1;
			return;
		}
	/* none free: kept, not freed while the GPU may use it */
}

static void fx_free_buried(void)
{
	++g_fx_frame;
	for (int i = 0; i < FX_GRAVES; ++i)
		if (g_fx_grave[i].used &&
		    g_fx_frame - g_fx_grave[i].frame > FX_GPU_FRAMES) {
			if (g_fx_grave[i].tex.data)
				C3D_TexDelete(&g_fx_grave[i].tex);
			linearFree(g_fx_grave[i].geo);
			g_fx_grave[i].used = 0;
		}
}

static void fx_forget(struct fx_spell *s)
{
	for (u32 i = 0; i < s->nsprites; ++i)
		fx_bury(&s->sprite[i].tex, s->sprite[i].geo);
	for (int i = 0; i < FX_PLAYS; ++i)
		if (g_fx_play[i].s == s)
			g_fx_play[i].s = NULL;
	for (int i = 0; i < FX_PARTICLES; ++i)
		if (g_fx_part[i].s == s)
			g_fx_part[i].s = NULL;
	free(s->file);
	memset(s, 0, sizeof(*s));
}

static int fx_find(const char *name, const char *names, size_t stride, u32 n)
{
	for (u32 i = 0; i < n; ++i)
		if (!memcmp(names + stride * i, name, 4))
			return (int)i;
	return -1;
}

/* reads and checks n bytes at *at of the file, or NULL */
static const u8 *fx_take(const u8 *f, size_t size, size_t *at, size_t n)
{
	const u8 *p = f + *at;

	if (*at + n > size)
		return NULL;
	*at += n;
	return p;
}

static int fx_load(struct fx_spell *s, int number)
{
	char path[64];
	size_t size = 0, at = 12;
	const u8 *p;
	u32 n;

	data_path(path, sizeof(path), "spells/%d.sfx", number);
	s->file = read_all(path, &size, 0);
	if (!s->file || size < 12 || memcmp(s->file, "XS3F0001", 8))
		return 0;
	memcpy(&n, s->file + 8, 4);
	for (u32 i = 0; i < n; ++i) {
		struct fx_sprite *sp = &s->sprite[s->nsprites];
		u32 t[5], b[2], vb, ib;

		p = fx_take(s->file, size, &at, 24);
		if (!p)
			return 0;
		memcpy(sp->name, p, 4);
		memcpy(t, p + 4, 20);
		p = fx_take(s->file, size, &at, t[4]);
		if (!p)
			return 0;
		if (s->nsprites < FX_SPRITES &&
		    (t[3] > 1 ?
			     C3D_TexInitMipmap(&sp->tex, t[1], t[2],
					       t[0] ? GPU_RGBA4 : GPU_RGB565) :
			     C3D_TexInit(&sp->tex, t[1], t[2],
					 t[0] ? GPU_RGBA4 : GPU_RGB565))) {
			u32 room = C3D_TexCalcTotalSize(sp->tex.size,
							sp->tex.maxLevel);

			memcpy(sp->tex.data, p, t[4] < room ? t[4] : room);
			C3D_TexFlush(&sp->tex);
			C3D_TexSetFilter(&sp->tex, GPU_LINEAR, GPU_LINEAR);
			C3D_TexSetWrap(&sp->tex, GPU_CLAMP_TO_EDGE,
				       GPU_CLAMP_TO_EDGE);
		}
		p = fx_take(s->file, size, &at, 40);
		if (!p)
			return 0;
		memcpy(b, p, 8);
		vb = 16 * b[0];
		ib = 2 * b[1];
		sp->b.verts = b[0];
		sp->b.indices = b[1];
		sp->b.voff = 0;
		sp->b.ioff = vb;
		memcpy(sp->b.org, p + 8, 32);
		p = fx_take(s->file, size, &at, vb + ib + (4 - ib % 4) % 4);
		if (!p)
			return 0;
		if (s->nsprites < FX_SPRITES) {
			sp->geo = linearAlloc(vb + ib);
			if (!sp->geo) {
				C3D_TexDelete(&sp->tex);
				return 0;
			}
			memcpy(sp->geo, p, vb + ib);
			++s->nsprites;
		}
	}
	p = fx_take(s->file, size, &at, 4);
	if (!p)
		return 0;
	memcpy(&n, p, 4);
	for (u32 i = 0; i < n; ++i) {
		struct fx_curve *c = &s->curve[s->ncurves];
		u32 points;

		p = fx_take(s->file, size, &at, 8);
		if (!p)
			return 0;
		memcpy(&points, p + 4, 4);
		if (s->ncurves < FX_CURVES) {
			memcpy(c->name, p, 4);
			c->n = points;
			c->p = (const float *)(s->file + at);
			++s->ncurves;
		}
		if (!fx_take(s->file, size, &at, 8 * points))
			return 0;
	}
	p = fx_take(s->file, size, &at, 4);
	if (!p)
		return 0;
	memcpy(&n, p, 4);
	for (u32 i = 0; i < n; ++i) {
		struct fx_gen *g = &s->gen[s->ngens];
		char sprite[4], curve[4];

		p = fx_take(s->file, size, &at, 12 + 8 + 84 + 4);
		if (!p)
			return 0;
		if (s->ngens >= FX_GENS)
			continue;
		memcpy(g->name, p, 4);
		memcpy(sprite, p + 4, 4);
		memcpy(curve, p + 8, 4);
		memcpy(&g->life, p + 12, 8);
		memcpy(g->offset, p + 20, 84);
		memcpy(&g->colour, p + 104, 4);
		g->sprite = fx_find(sprite, s->sprite[0].name,
				    sizeof(s->sprite[0]), s->nsprites);
		g->curve = fx_find(curve, s->curve[0].name, sizeof(s->curve[0]),
				   s->ncurves);
		++s->ngens;
	}
	p = fx_take(s->file, size, &at, 4);
	if (!p)
		return 0;
	memcpy(&n, p, 4);
	for (u32 i = 0; i < n; ++i) {
		struct fx_run *r = &s->run[s->nruns];

		p = fx_take(s->file, size, &at, 12);
		if (!p)
			return 0;
		if (s->nruns >= FX_RUNS)
			continue;
		memcpy(&r->start, p, 8);
		r->gen = fx_find((const char *)p + 8, s->gen[0].name,
				 sizeof(s->gen[0]), s->ngens);
		if (r->gen >= 0)
			++s->nruns;
	}
	s->number = number;
	return 1;
}

static struct fx_spell *fx_spell(int number)
{
	struct fx_spell *old = &g_fx_spell[0];

	for (int i = 0; i < FX_SPELLS; ++i) {
		if (g_fx_spell[i].file && g_fx_spell[i].number == number) {
			g_fx_spell[i].used = ++g_fx_tick;
			return &g_fx_spell[i];
		}
		if (g_fx_spell[i].used < old->used)
			old = &g_fx_spell[i];
	}
	fx_forget(old);
	if (!fx_load(old, number)) {
		fx_forget(old);
		return NULL;
	}
	old->used = ++g_fx_tick;
	return old;
}

/* spell number's effect at a place, if its file is on the card */
static void fx_play(int number, const float *at)
{
	struct fx_spell *s = fx_spell(number);
	struct fx_play *slot = NULL;

	if (!s || !s->nruns)
		return;
	for (int i = 0; i < FX_PLAYS && !slot; ++i)
		if (!g_fx_play[i].s)
			slot = &g_fx_play[i];
	if (!slot)
		slot = &g_fx_play[0];
	memset(slot, 0, sizeof(*slot));
	slot->s = s;
	memcpy(slot->at, at, sizeof(slot->at));
	for (u32 i = 0; i < s->nruns; ++i) {
		const struct fx_run *r = &s->run[i];
		float end = r->start + r->ticks + s->gen[r->gen].life;

		slot->next[i] = r->start;
		if (end > slot->end)
			slot->end = end;
	}
	log_line("spell effect %d: %lu runs\n", number,
		 (unsigned long)s->nruns);
}

static void fx_spawn(struct fx_play *pl, int gen)
{
	const struct fx_gen *g = &pl->s->gen[gen];

	for (int i = 0; i < FX_PARTICLES; ++i) {
		struct fx_particle *q = &g_fx_part[i];

		if (q->s)
			continue;
		q->s = pl->s;
		q->gen = gen;
		q->age = 0.0f;
		for (int c = 0; c < 3; ++c) {
			q->pos[c] = pl->at[c] + g->offset[c];
			q->vel[c] = g->vel[c];
			q->turn[c] = g->turn[c];
			q->size[c] = g->size[c];
		}
		return;
	}
}

/* how much of a curve, 0 to 1, part of the way through a life */
static float fx_curve(const struct fx_curve *c, float part)
{
	for (u32 k = 0; k + 1 < c->n; ++k) {
		float t0 = c->p[2 * k], t1 = c->p[2 * k + 2];

		if (part <= t1) {
			float w = t1 > t0 ? (part - t0) / (t1 - t0) : 0.0f;
			float v = c->p[2 * k + 1] +
				  (c->p[2 * k + 3] - c->p[2 * k + 1]) * w;

			return fminf(1.0f, fmaxf(0.0f, 2.0f * v));
		}
	}
	return 0.0f;
}

static u8 fx_byte(u32 colour, int shift, float k)
{
	return (u8)fminf(255.0f, ((colour >> shift) & 0xFF) * 2.0f * k);
}

static void set_pass(int blended);

static void draw_effects(const C3D_Mtx *view, u32 *tris)
{
	float ticks = g_dt * 60.0f;
	C3D_TexEnv *env = C3D_GetTexEnv(1);
	int drew = 0;

	fx_free_buried();

	for (int i = 0; i < FX_PLAYS; ++i) {
		struct fx_play *pl = &g_fx_play[i];

		if (!pl->s)
			continue;
		pl->t += ticks;
		for (u32 k = 0; k < pl->s->nruns; ++k) {
			const struct fx_run *r = &pl->s->run[k];
			float every = pl->s->gen[r->gen].every;

			while (pl->next[k] <= pl->t &&
			       pl->next[k] < r->start + r->ticks) {
				fx_spawn(pl, r->gen);
				pl->next[k] = every > 0.0f ?
						      pl->next[k] + every :
						      r->start + r->ticks;
			}
		}
		if (pl->t > pl->end)
			pl->s = NULL;
	}
	for (int i = 0; i < FX_PARTICLES; ++i) {
		struct fx_particle *q = &g_fx_part[i];
		const struct fx_gen *g;
		const struct fx_sprite *sp;
		float k = 1.0f;
		C3D_Mtx mv = *view;

		if (!q->s)
			continue;
		g = &q->s->gen[q->gen];
		q->age += ticks;
		if (q->age >= g->life || g->sprite < 0) {
			q->s = NULL;
			continue;
		}
		for (int c = 0; c < 3; ++c) {
			q->vel[c] += g->acc[c] * ticks;
			q->pos[c] += q->vel[c] * ticks;
			q->size[c] += g->grow[c] * ticks;
			q->turn[c] += g->spin[c] * ticks;
		}
		if (g->curve >= 0)
			k = fx_curve(&q->s->curve[g->curve], q->age / g->life);
		if (!drew) {
			/* light added; colour and fade by a constant stage */
			C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
				       GPU_SRC_ALPHA, GPU_ONE, GPU_SRC_ALPHA,
				       GPU_ONE);
			C3D_TexEnvInit(env);
			C3D_TexEnvSrc(env, C3D_Both, GPU_PREVIOUS, GPU_CONSTANT,
				      0);
			C3D_TexEnvFunc(env, C3D_Both, GPU_MODULATE);
			drew = 1;
		}
		C3D_TexEnvColor(
			env, (u32)fx_byte(g->colour, 0, 1.0f) |
				     (u32)fx_byte(g->colour, 8, 1.0f) << 8 |
				     (u32)fx_byte(g->colour, 16, 1.0f) << 16 |
				     (u32)fx_byte(g->colour, 24, k) << 24);
		sp = &q->s->sprite[g->sprite];
		Mtx_Translate(&mv, q->pos[0], q->pos[1], q->pos[2], true);
		if (fabsf(g->turn[0]) < 1e-3f && fabsf(g->turn[1]) < 1e-3f &&
		    fabsf(g->spin[0]) < 1e-6f && fabsf(g->spin[1]) < 1e-6f) {
			/*
			 * not tilted: it faces the camera, turned only in the
			 * screen's plane, and its up (FFXI's -y) the screen's
			 */
			for (int r = 0; r < 3; ++r) {
				mv.r[r].x = r == 0 ? 1.0f : 0.0f;
				mv.r[r].y = r == 1 ? 1.0f : 0.0f;
				mv.r[r].z = r == 2 ? 1.0f : 0.0f;
			}
			Mtx_RotateZ(&mv, q->turn[2], true);
			Mtx_Scale(&mv, q->size[0], -q->size[1], q->size[2]);
		} else {
			Mtx_RotateX(&mv, q->turn[0], true);
			Mtx_RotateY(&mv, q->turn[1], true);
			Mtx_RotateZ(&mv, q->turn[2], true);
			Mtx_Scale(&mv, q->size[0], q->size[1], q->size[2]);
		}
		draw_with(&sp->b, sp->geo, &mv, (C3D_Tex *)&sp->tex, tris);
	}
	if (drew) {
		C3D_TexEnvInit(env);
		set_pass(1);
	}
}

/*
 * Spell effects recorded from the PC client (tools/fxrec3ds.py's
 * spells/<n>.rfx, n the animation the server names for the spell's
 * result): its frames played RFX_FPS a second where the spell lands,
 * each frame's batches with their textures, light added or blended as
 * recorded. RFX_SPELLS spells' files kept, RFX_PLAYS playing.
 */
#define RFX_SPELLS 32
/*
 * the linear memory the effects kept may take: a melee hit's is a tenth
 * of a weapon skill's, so they are kept by size, the least used let go.
 * Characters come first: gear.c asks for it back (rfx_make_room).
 */
#define RFX_KEPT (4u << 20)
#define RFX_PLAYS 8
/* a world recording's number: WORLD_RFX and its model's */
#define WORLD_RFX 100000
#define RFX_TEXTURES 16
_Static_assert(FX_GRAVES >=
		       RFX_SPELLS * (RFX_TEXTURES + 1) + FX_SPELLS * FX_SPRITES,
	       "a grave for all the effects hold");
#define RFX_ATEST 1
#define RFX_ADDED 2
#define RFX_BLENDED 4
#define RFX_ALPHA4X 8
/*
 * a batch placed on the line from the caster to the target: its place in
 * bits 8 to 15, in RFX_LINE_STEPS, turned as the line runs; at 0, the
 * caster's own, as the caster faces
 */
#define RFX_ON_LINE 16
#define RFX_FACES_CAMERA 32 /* a sprite the PC turned to its camera */
/* an ability's part on those it reaches besides its caster */
#define RFX_OTHERS 64
/* shown only on the targets after the first, and on those too */
#define RFX_LATER 128
#define RFX_EACH 0x10000
#define RFX_LINE_STEPS 20.0f
struct rfx_batch {
	struct pack_batch b;
	u32 tex, flags;
};
static struct rfx_spell {
	int number;
	u32 used;
	u8 *geo; /* every frame's vertices and indices, in linear memory */
	u32 ntex, fps, nframes, part, nbatches; /* part: where it lands */
	C3D_Tex tex[RFX_TEXTURES];
	struct rfx_batch *batch; /* all frames' */
	u32 *first; /* each frame's first batch; first[nframes] the end */
	u32 lead_ms; /* from where it lands to its first drawing */
	u32 bytes; /* the linear memory its textures and vertices take */
} g_rfx[RFX_SPELLS];
/* a playing effect follows its caster and target, where last seen */
static struct rfx_play {
	struct rfx_spell *s;
	u32 caster, id;
	int landing; /* on a target after the action's first */
	float from[3], at[3], yaw, t; /* yaw: the caster's */
} g_rfx_play[RFX_PLAYS];
static u32 g_rfx_tick;
static const u8 *spell_row(u16 id);
static u16 spell_targets(u16 id);
static u16 ability_targets(u16 id);
static const u8 *ability_row(u16 id);
/* who a spell may target (spellinfo.bin): us, and an enemy */
#define TARGETS_US 0x01
#define TARGETS_ENEMY 0x20

static void rfx_forget(struct rfx_spell *r)
{
	static const C3D_Tex none;

	for (u32 i = 0; i < r->ntex; ++i)
		fx_bury(&r->tex[i], NULL);
	if (r->geo)
		fx_bury((C3D_Tex *)&none, r->geo);
	for (int i = 0; i < RFX_PLAYS; ++i)
		if (g_rfx_play[i].s == r)
			g_rfx_play[i].s = NULL;
	free(r->batch);
	free(r->first);
	memset(r, 0, sizeof(*r));
}

/*
 * The last rfx_load failed for want of memory, not of its file: RFX_HEAP
 * or RFX_LINEAR, the pool that was short, with the bytes it asked for
 */
enum { RFX_HEAP = 1, RFX_LINEAR };
static int g_rfx_short;
static size_t g_rfx_short_bytes;

/*
 * A compressed effect is read whole when the heap keeps RFX_WHOLE_FLOOR
 * free besides, and decompressed from memory: the card is read in one go
 * rather than a little at a time. The packed copy is taken after the
 * unpacked one and freed at once, so it leaves no hole.
 */
#define RFX_WHOLE_FLOOR (3u << 20)
/* the reader's last read: whole or not, and how long it decompressed */
static int g_rfx_whole;
static u32 g_rfx_unpack_ms;
/* why read_rfx last gave NULL with a size, for the log */
enum { RFX_WHY_OPEN = 1, RFX_WHY_ROOM, RFX_WHY_UNPACK, RFX_WHY_PLAIN };
static int g_rfx_why, g_rfx_errno;

/* f's n packed bytes decompressed into out: 1 when they were */
static int unpack_rfx(FILE *f, u8 *out, size_t n)
{
	long packed = fseek(f, 0, SEEK_END) ? 0 : ftell(f);
	u8 *in = NULL;
	u64 from;
	int ok;

	g_rfx_whole = 0;
	if (packed > 0 &&
	    heap_free_kb() >= (RFX_WHOLE_FLOOR + (u32)packed) >> 10)
		in = malloc(packed);
	rewind(f);
	if (in && fread(in, 1, packed, f) == (size_t)packed) {
		g_rfx_whole = 1;
		from = osGetTime();
		ok = decompress(out, n, NULL, in, packed);
	} else {
		rewind(f);
		from = osGetTime();
		ok = decompress(out, n, decompressCallback_Stdio, f, 0);
	}
	g_rfx_unpack_ms = (u32)(osGetTime() - from);
	free(in);
	return ok;
}

/*
 * An effect's file: compressed (tools/lz11.py, its first byte 0x11) it is
 * decompressed as it is read, so that only what it makes is held. NULL
 * with *size 0 when there is none, or not 0 when the heap had no room.
 */
static u8 *read_rfx(const char *path, size_t *size)
{
	FILE *f = fopen(path, "rb");
	decompressType type;
	size_t n = 0;
	u8 *out = NULL;
	int c;

	*size = 0;
	g_rfx_why = 0;
	g_rfx_errno = 0;
	if (!f) {
		/* not there, or not opened now: tried again later */
		*size = errno != ENOENT;
		g_rfx_why = RFX_WHY_OPEN;
		g_rfx_errno = errno;
		return NULL;
	}
	c = fgetc(f);
	rewind(f);
	if (c != DECOMPRESS_LZ11) {
		fclose(f);
		out = read_all(path, size, 0);
		if (!out && !*size)
			*size = 1;
		if (!out)
			g_rfx_why = RFX_WHY_PLAIN;
		return out;
	}
	if (decompressHeader(&type, &n, decompressCallback_Stdio, f, 0) >= 0 &&
	    type == DECOMPRESS_LZ11 && n) {
		out = malloc(n);
		g_rfx_why = out ? 0 : RFX_WHY_ROOM;
		if (out && !unpack_rfx(f, out, n)) {
			g_rfx_why = RFX_WHY_UNPACK;
			g_rfx_errno = errno;
			free(out);
			out = NULL;
		}
	}
	fclose(f);
	*size = n;
	return out;
}

static void rfx_path(int number, char *path, size_t size)
{
	if (number >= WORLD_RFX)
		data_path(path, size, "world/%d.rfx", number - WORLD_RFX);
	else
		data_path(path, size, "spells/%d.rfx", number);
}

/* effect number made from its file's bytes f, which stay the caller's */
static int rfx_load(struct rfx_spell *r, int number, const u8 *f, size_t size)
{
	size_t at = 12, geo_bytes = 0, pass;
	u32 n;
	int ok = 0;

	if (size < 12 || memcmp(f, "XR3F0001", 8))
		goto done;
	memcpy(&n, f + 8, 4);
	for (u32 i = 0; i < n; ++i) {
		u32 t[5];

		if (at + 20 > size)
			goto done;
		memcpy(t, f + at, 20);
		at += 20;
		if (at + t[4] > size)
			goto done;
		if (r->ntex < RFX_TEXTURES) {
			C3D_Tex *tx = &r->tex[r->ntex];
			bool made =
				t[3] > 1 ?
					C3D_TexInitMipmap(tx, t[1], t[2],
							  t[0] ? GPU_RGBA4 :
								 GPU_RGB565) :
					C3D_TexInit(tx, t[1], t[2],
						    t[0] ? GPU_RGBA4 :
							   GPU_RGB565);

			if (made) {
				u32 room = C3D_TexCalcTotalSize(tx->size,
								tx->maxLevel);

				r->bytes += room;
				memcpy(tx->data, f + at,
				       t[4] < room ? t[4] : room);
				C3D_TexFlush(tx);
				C3D_TexSetFilter(tx, GPU_LINEAR, GPU_LINEAR);
			}
			++r->ntex;
		}
		at += t[4];
	}
	if (at + 12 > size)
		goto done;
	memcpy(&r->fps, f + at, 4);
	memcpy(&r->nframes, f + at + 4, 4);
	memcpy(&r->part, f + at + 8, 4);
	at += 12;
	/* twice: first how much there is, then copied */
	for (pass = 0; pass < 2; ++pass) {
		size_t a = at, g = 0;
		u32 k = 0;

		for (u32 fr = 0; fr < r->nframes; ++fr) {
			u32 nb;

			if (pass)
				r->first[fr] = k;
			if (a + 4 > size)
				goto done;
			memcpy(&nb, f + a, 4);
			a += 4;
			for (u32 b = 0; b < nb; ++b) {
				u32 h[4], vb, ib;

				if (a + 48 > size)
					goto done;
				memcpy(h, f + a, 16);
				vb = 16 * h[2];
				ib = 2 * h[3];
				if (a + 48 + vb + ib > size)
					goto done;
				if (pass) {
					struct rfx_batch *x = &r->batch[k];

					x->tex = h[0];
					x->flags = h[1];
					x->b.flags = (h[1] & RFX_ATEST ?
							      B_ATEST :
							      0) |
						     B_VALPHA |
						     (h[1] & RFX_ALPHA4X ?
							      B_ALPHA2X :
							      0);
					x->b.verts = h[2];
					x->b.indices = h[3];
					x->b.voff = (u32)g;
					x->b.ioff = (u32)g + vb;
					memcpy(x->b.org, f + a + 16, 32);
					memcpy(r->geo + g, f + a + 48, vb + ib);
				}
				g += (vb + ib + 15) & ~15u;
				a += 48 + vb + ib + (4 - ib % 4) % 4;
				++k;
			}
		}
		if (!pass) {
			geo_bytes = g;
			r->nbatches = k;
			r->batch = calloc(k ? k : 1, sizeof(*r->batch));
			r->first = calloc(r->nframes + 1, sizeof(*r->first));
			r->geo = geo_bytes ? linearAlloc(geo_bytes) : NULL;
			r->bytes += (u32)geo_bytes;
			if (!r->batch || !r->first) {
				g_rfx_short = RFX_HEAP;
				g_rfx_short_bytes = k * sizeof(*r->batch);
				goto done;
			}
			if (geo_bytes && !r->geo) {
				g_rfx_short = RFX_LINEAR;
				g_rfx_short_bytes = geo_bytes;
				goto done;
			}
		} else {
			r->first[r->nframes] = k;
		}
	}
	for (u32 fr = r->part; fr < r->nframes; ++fr)
		if (r->first[fr + 1] > r->first[fr]) {
			r->lead_ms = (fr - r->part) * 1000u / r->fps;
			break;
		}
	if (r->geo)
		GSPGPU_FlushDataCache(r->geo, geo_bytes);
	r->number = number;
	ok = 1;
done:
	return ok;
}

/*
 * The effects' files are read by a thread of their own, as a large one
 * takes the card a few hundred milliseconds; the main thread makes each
 * from its bytes (rfx_take()). A slot is the main thread's while free,
 * read, missing or short, and the reader's while wanted. Short is a file
 * the heap had no room for. A file short of memory, read or made, is
 * tried again every RFX_AGAIN_MS while its cast is not RFX_LATE_MS late,
 * as the offline server's heap use comes and goes. Given up, its effect
 * is asked for again after RFX_RETRY_MS.
 */
enum { RFX_FREE, RFX_WANTED, RFX_READ, RFX_MISSING, RFX_SHORT };
#define RFX_RETRY_MS 2000
#define RFX_AGAIN_MS 200
static u64 g_rfx_retry; /* no reads asked for before it */
#define RFX_ASKS 8
static struct {
	int number;
	u32 state; /* __atomic */
	u8 *file;
	size_t size;
	int why, err; /* read_rfx's g_rfx_why and g_rfx_errno */
	u64 first, again; /* the main thread's: its first try and next */
} g_rfx_ask[RFX_ASKS];
static LightEvent g_rfx_event;
static Thread g_rfx_reader;
static int g_rfx_quit; /* __atomic */
/* effects with no file, not asked for again */
#define RFX_NONE 32
static int g_rfx_none[RFX_NONE], g_rfx_nones;
/*
 * Effects played before their file was read, started once it is: as
 * late as the reading took, so they keep time with their sounds
 */
static struct rfx_wait {
	int number;
	u32 caster, id;
	int landing;
	float at[3];
	u64 asked;
} g_rfx_wait[RFX_PLAYS];
/* one asked for longer ago than this is not started when it comes */
#define RFX_LATE_MS 1500
/* a read longer than this is logged, with how long the card was busy */
#define RFX_SLOW_MS 200

static void rfx_reader(void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&g_rfx_quit, __ATOMIC_ACQUIRE)) {
		LightEvent_Wait(&g_rfx_event);
		for (int i = 0; i < RFX_ASKS; ++i) {
			char path[64];
			u32 state = RFX_MISSING;
			u64 asked = osGetTime(), locked;

			if (__atomic_load_n(&g_rfx_ask[i].state,
					    __ATOMIC_ACQUIRE) != RFX_WANTED)
				continue;
			rfx_path(g_rfx_ask[i].number, path, sizeof(path));
			io_lock_first();
			locked = osGetTime();
			g_rfx_ask[i].file = read_rfx(path, &g_rfx_ask[i].size);
			g_rfx_ask[i].why = g_rfx_why;
			g_rfx_ask[i].err = g_rfx_errno;
			io_unlock();
			if (osGetTime() - asked >= RFX_SLOW_MS) {
				log_line("effect %d: card free in %lu ms, ",
					 g_rfx_ask[i].number,
					 (unsigned long)(locked - asked));
				log_line("read in %lu ms (%s, %lu unpacking)\n",
					 (unsigned long)(osGetTime() - locked),
					 g_rfx_whole ? "whole" : "streamed",
					 (unsigned long)g_rfx_unpack_ms);
			}
			if (g_rfx_ask[i].file)
				state = RFX_READ;
			else if (g_rfx_ask[i].size)
				state = RFX_SHORT;
			__atomic_store_n(&g_rfx_ask[i].state, state,
					 __ATOMIC_RELEASE);
		}
	}
}

static void start_rfx_reader(void)
{
	s32 prio = 0x30;

	LightEvent_Init(&g_rfx_event, RESET_ONESHOT);
	svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
	/*
	 * above the main thread, on its core: it mostly waits on the card,
	 * and so takes the core only for a moment between its reads
	 */
	g_rfx_reader =
		threadCreate(rfx_reader, NULL, 32 * 1024, prio - 1, 2, false);
	/* the New 3DS's third core, where decompressing slows nothing */
	if (!g_rfx_reader)
		g_rfx_reader = threadCreate(rfx_reader, NULL, 32 * 1024,
					    prio - 1, -2, false);
}

static void stop_rfx_reader(void)
{
	if (!g_rfx_reader)
		return;
	__atomic_store_n(&g_rfx_quit, 1, __ATOMIC_RELEASE);
	LightEvent_Signal(&g_rfx_event);
	threadJoin(g_rfx_reader, U64_MAX);
	threadFree(g_rfx_reader);
	g_rfx_reader = NULL;
	for (int i = 0; i < RFX_ASKS; ++i) {
		free(g_rfx_ask[i].file);
		g_rfx_ask[i].file = NULL;
		g_rfx_ask[i].state = RFX_FREE;
	}
}

static struct rfx_spell *rfx_kept(int number)
{
	for (int i = 0; i < RFX_SPELLS; ++i)
		if (g_rfx[i].first && g_rfx[i].number == number) {
			g_rfx[i].used = ++g_rfx_tick;
			return &g_rfx[i];
		}
	return NULL;
}

/* number made from its file f in a slot of g_rfx, the least used's */
/* the least used effect kept and not playing, or NULL */
static struct rfx_spell *rfx_idle(void)
{
	struct rfx_spell *old = NULL;

	for (int i = 0; i < RFX_SPELLS; ++i) {
		int playing = 0;

		/* a world model's (a home point's crystal) shows always */
		if (!g_rfx[i].first || g_rfx[i].number >= WORLD_RFX)
			continue;
		for (int k = 0; k < RFX_PLAYS; ++k)
			playing |= g_rfx_play[k].s == &g_rfx[i];
		if (!playing && (!old || g_rfx[i].used < old->used))
			old = &g_rfx[i];
	}
	return old;
}

static struct rfx_spell *rfx_make(int number, const u8 *f, size_t size)
{
	struct rfx_spell *old = NULL;
	u64 from = svcGetSystemTick();
	u32 kept = 0;

	for (int i = 0; i < RFX_SPELLS; ++i)
		kept += g_rfx[i].first ? g_rfx[i].bytes : 0;
	/* room made for it: the least used let go while over the budget */
	while (kept + size > RFX_KEPT) {
		struct rfx_spell *idle = rfx_idle();

		if (!idle)
			break;
		kept -= idle->bytes;
		rfx_forget(idle);
	}
	for (int i = 0; i < RFX_SPELLS && !old; ++i)
		if (!g_rfx[i].first)
			old = &g_rfx[i];
	if (!old)
		old = rfx_idle();
	if (!old)
		return NULL;
	rfx_forget(old);
	g_rfx_short = 0;
	if (!rfx_load(old, number, f, size)) {
		rfx_forget(old);
		if (!g_rfx_short)
			return NULL;
		/* no room: the others not playing go, and it is tried again */
		for (int i = 0; i < RFX_SPELLS; ++i) {
			int playing = 0;

			for (int k = 0; k < RFX_PLAYS; ++k)
				playing |= g_rfx_play[k].s == &g_rfx[i];
			if (&g_rfx[i] != old && !playing)
				rfx_forget(&g_rfx[i]);
		}
		log_line("recorded effect %d: no room, others let go\n",
			 number);
		g_rfx_short = 0;
		if (!rfx_load(old, number, f, size)) {
			rfx_forget(old);
			/*
			 * The far cells go too, as for a character: freed
			 * once the GPU is done with them, for rfx_take's
			 * next try
			 */
			if (g_rfx_short == RFX_LINEAR)
				cap_cells();
			return NULL;
		}
	}
	old->used = ++g_rfx_tick;
	log_line("recorded effect %d made in %lu ms\n", number,
		 (unsigned long)((svcGetSystemTick() - from) /
				 (SYSCLOCK_ARM11 / 1000)));
	return old;
}

/*
 * gear.c's room for a character (gear_room_hook): the effects kept and
 * not playing are let go, the least used first; 1 while any of theirs is
 * still to be freed
 */
static int rfx_make_room(void)
{
	struct rfx_spell *idle = rfx_idle();

	for (int i = 0; i < FX_GRAVES; ++i)
		if (g_fx_grave[i].used)
			return 1;
	if (!idle)
		return cap_cells();
	log_line("recorded effect %d let go for a character\n", idle->number);
	rfx_forget(idle);
	return 1;
}

/*
 * Effect number's file there but not read for want of the heap (size
 * bytes of it): every effect waits RFX_RETRY_MS. Said once an effect.
 */
static void rfx_short(int number, size_t size, int why, int err)
{
	static const char *const whys[] = { "?", "open", "malloc", "unpack",
					    "plain" };
	static int said[32];
	static u32 n;

	g_rfx_retry = osGetTime() + RFX_RETRY_MS;
	for (u32 i = 0; i < n && i < ARRAY_SIZE(said); ++i)
		if (said[i] == number)
			return;
	said[n++ % ARRAY_SIZE(said)] = number;
	log_line("recorded effect %d: not read (%lu KB, %s, errno %d), ",
		 number, (unsigned long)(size >> 10),
		 whys[why >= 0 && why < (int)ARRAY_SIZE(whys) ? why : 0], err);
	log_line("%lu KB heap free, ", heap_free_kb());
	log_line("%lu KB at most in a block\n",
		 (unsigned long)(heap_largest() >> 10));
}

/* effect number's file read, but not made for want of g_rfx_short's pool */
static void rfx_unmade(int number)
{
	if (!g_rfx_short)
		return;
	log_line("recorded effect %d: not made (%lu KB of %s), ", number,
		 (unsigned long)(g_rfx_short_bytes >> 10),
		 g_rfx_short == RFX_LINEAR ? "linear" : "heap");
	log_line("%lu KB linear free, %lu KB heap free\n",
		 (unsigned long)(linearSpaceFree() >> 10), heap_free_kb());
}

/*
 * Ask slot i, short of memory now: 1 when it is tried again later, else
 * 0 and it is given up
 */
static int rfx_again(int i, u64 now)
{
	if (!g_rfx_ask[i].first)
		g_rfx_ask[i].first = now;
	if (now - g_rfx_ask[i].first + RFX_AGAIN_MS < RFX_LATE_MS) {
		g_rfx_ask[i].again = now + RFX_AGAIN_MS;
		return 1;
	}
	g_rfx_ask[i].first = 0;
	g_rfx_ask[i].again = 0;
	return 0;
}

/*
 * Effect number when it is made, else NULL: then its file is asked for,
 * once, unless it has none
 */
static struct rfx_spell *rfx_spell(int number)
{
	struct rfx_spell *r = rfx_kept(number);
	int free_slot = -1;

	if (r)
		return r;
	for (int i = 0; i < g_rfx_nones && i < RFX_NONE; ++i)
		if (g_rfx_none[i] == number)
			return NULL;
	if (!g_rfx_reader) {
		char path[64];
		size_t size = 0;
		u8 *f;

		rfx_path(number, path, sizeof(path));
		f = read_rfx(path, &size);
		if (!f && !size)
			g_rfx_none[g_rfx_nones++ % RFX_NONE] = number;
		else if (!f)
			rfx_short(number, size, g_rfx_why, g_rfx_errno);
		if (!f)
			return NULL;
		r = rfx_make(number, f, size);
		if (!r)
			rfx_unmade(number);
		free(f);
		return r;
	}
	if (osGetTime() < g_rfx_retry)
		return NULL;
	for (int i = 0; i < RFX_ASKS; ++i) {
		u32 state =
			__atomic_load_n(&g_rfx_ask[i].state, __ATOMIC_ACQUIRE);

		if (state != RFX_FREE && g_rfx_ask[i].number == number)
			return NULL;
		if (state == RFX_FREE && free_slot < 0)
			free_slot = i;
	}
	if (free_slot >= 0) {
		g_rfx_ask[free_slot].number = number;
		__atomic_store_n(&g_rfx_ask[free_slot].state, RFX_WANTED,
				 __ATOMIC_RELEASE);
		LightEvent_Signal(&g_rfx_event);
	}
	return NULL;
}

static void rfx_start(struct rfx_spell *r, u32 caster, u32 id, const float *at,
		      int landing, float late)
{
	struct rfx_play *slot = &g_rfx_play[0];

	if (!r->nframes || !r->fps)
		return;
	for (int i = 0; i < RFX_PLAYS; ++i)
		if (!g_rfx_play[i].s) {
			slot = &g_rfx_play[i];
			break;
		}
	slot->s = r;
	slot->caster = caster;
	slot->id = id;
	slot->landing = landing;
	memcpy(slot->at, at, sizeof(slot->at));
	memcpy(slot->from, place_of(caster) ? place_of(caster) : at,
	       sizeof(slot->from));
	slot->yaw = atan2f(slot->from[2] - at[2], at[0] - slot->from[0]);
	slot->t =
		(r->part < r->nframes ? (float)r->part / r->fps : 0.0f) + late;
}

/*
 * animation number's recorded effect from caster to target id, if its
 * file is here: at once when it is made, else once its file is read.
 * landing: on a target after the action's first, which shows only some
 * of its parts
 */
static void rfx_play(int number, u32 caster, u32 id, const float *at,
		     int landing)
{
	struct rfx_spell *r = rfx_spell(number);
	struct rfx_wait *w = &g_rfx_wait[0];

	if (r) {
		rfx_start(r, caster, id, at, landing, 0.0f);
		log_line("recorded effect %d: %lu frames\n", number,
			 (unsigned long)r->nframes);
		return;
	}
	for (int i = 0; i < RFX_PLAYS; ++i)
		if (!g_rfx_wait[i].number) {
			w = &g_rfx_wait[i];
			break;
		}
	w->number = number;
	w->caster = caster;
	w->id = id;
	w->landing = landing;
	memcpy(w->at, at, sizeof(w->at));
	w->asked = osGetTime();
}

/* the files read since the last frame made, and what waits on them begun */
static void rfx_take(void)
{
	u64 now = osGetTime();

	for (int i = 0; i < RFX_ASKS; ++i) {
		u32 state =
			__atomic_load_n(&g_rfx_ask[i].state, __ATOMIC_ACQUIRE);
		int number = g_rfx_ask[i].number;
		struct rfx_spell *r = NULL;

		if (state != RFX_READ && state != RFX_MISSING &&
		    state != RFX_SHORT)
			continue;
		if (now < g_rfx_ask[i].again)
			continue;
		if (state == RFX_SHORT && g_rfx_ask[i].again) {
			/* read again by the reader */
			g_rfx_ask[i].again = 0;
			__atomic_store_n(&g_rfx_ask[i].state, RFX_WANTED,
					 __ATOMIC_RELEASE);
			LightEvent_Signal(&g_rfx_event);
			continue;
		}
		if (state == RFX_SHORT && g_rfx_ask[i].why == RFX_WHY_ROOM &&
		    rfx_again(i, now))
			continue;
		if (state == RFX_READ) {
			r = rfx_make(number, g_rfx_ask[i].file,
				     g_rfx_ask[i].size);
			if (!r && g_rfx_short && rfx_again(i, now))
				continue;
			if (!r)
				rfx_unmade(number);
		} else if (state == RFX_MISSING) {
			g_rfx_none[g_rfx_nones++ % RFX_NONE] = number;
		} else {
			rfx_short(number, g_rfx_ask[i].size, g_rfx_ask[i].why,
				  g_rfx_ask[i].err);
		}
		g_rfx_ask[i].first = 0;
		g_rfx_ask[i].again = 0;
		free(g_rfx_ask[i].file);
		g_rfx_ask[i].file = NULL;
		__atomic_store_n(&g_rfx_ask[i].state, RFX_FREE,
				 __ATOMIC_RELEASE);
		for (int k = 0; k < RFX_PLAYS; ++k) {
			struct rfx_wait *w = &g_rfx_wait[k];

			if (w->number != number)
				continue;
			w->number = 0;
			if (r && now - w->asked >= RFX_LATE_MS)
				log_line(
					"recorded effect %d: read %lu ms late, not played\n",
					number,
					(unsigned long)(now - w->asked));
			if (r && now - w->asked < RFX_LATE_MS) {
				rfx_start(r, w->caster, w->id, w->at,
					  w->landing,
					  (now - w->asked) / 1000.0f);
				log_line("recorded effect %d: %lu ms late\n",
					 number,
					 (unsigned long)(now - w->asked));
			}
		}
	}
}

/*
 * The sounds an animation plays where the spell lands, recorded from the
 * PC client with its effect (fxrec3ds.py's spells/sounds.bin): each
 * sound's milliseconds after it lands. SOUNDS_DUE wait at once.
 */
#define SOUNDS_DUE 16
static struct {
	u64 due;
	u32 se; /* 0: none waiting */
} g_sound_due[SOUNDS_DUE];
static void effect(int number);

/*
 * A player's melee miss, or a hit by a weapon with no recorded sounds:
 * the swing as it lands. A recorded hit plays its weapon's sounds.
 */
#define SWING_SOUND 5054
#define SWING_MS 200
/* monsters nearer than this are heard */
#define MONSTER_HEARD 30.0f

static void sound_later(u32 se, u32 ms)
{
	for (int j = 0; j < SOUNDS_DUE; ++j)
		if (!g_sound_due[j].se) {
			g_sound_due[j].due = osGetTime() + ms;
			g_sound_due[j].se = se;
			return;
		}
}

/*
 * A monster's own sounds (tools/sounds3ds.py's monster_sounds.bin, rows
 * by model) as it attacks, is hit or dies (MONSTER_*): for each of the
 * model's rows of that, one of its choices, as the game picks, its start
 * after (in sixtieths). A choice of 0 is no sound.
 */
enum { MONSTER_ATTACKS, MONSTER_IS_HIT, MONSTER_DIES };
#define MSOUND_ROW 40
#define MSOUND_CHOICES 8

static void monster_sound(u16 model, int action)
{
	static u8 *table;
	static size_t size;
	static int loaded;
	u32 n, lo = 0, hi;

	if (!loaded) {
		loaded = 1;
		table = read_all(DATA_FILE("monster_sounds.bin"), &size, 0);
		if (table && (size < 12 || memcmp(table, "XM3S0001", 8))) {
			free(table);
			table = NULL;
		}
	}
	if (!table)
		return;
	memcpy(&n, table + 8, 4);
	if (12 + (size_t)n * MSOUND_ROW > size)
		return;
	/* the model's first row */
	hi = n;
	while (lo < hi) {
		u32 mid = (lo + hi) / 2;
		u16 m;

		memcpy(&m, table + 12 + mid * MSOUND_ROW, 2);
		if (m < model)
			lo = mid + 1;
		else
			hi = mid;
	}
	for (; lo < n; ++lo) {
		const u8 *row = table + 12 + lo * MSOUND_ROW;
		u16 m, start;
		u32 se;

		memcpy(&m, row, 2);
		if (m != model)
			break;
		if (row[2] != action || !row[3] || row[3] > MSOUND_CHOICES)
			continue;
		memcpy(&start, row + 4, 2);
		memcpy(&se, row + 8 + 4 * (rand() % row[3]), 4);
		if (se)
			sound_later(se, start * 1000u / 60u);
	}
}

/*
 * Entity id's sounds, if it is near enough to hear: a monster's own, a
 * player's its race's and face's voice (as tools/sounds3ds.py numbers it)
 */
#define VOICE 0x8000
#define VOICE_FACES 32
static float distance_to(int i);

static void monster_heard(u32 id, int action)
{
	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];

		if (!e->seen || e->id != id)
			continue;
		if (id != g_zone.login->character &&
		    distance_to(i) >= MONSTER_HEARD)
			return;
		if (e->kind == XI_MODEL) {
			monster_sound(e->model, action);
		} else if ((e->kind == XI_PLAYER || e->kind == XI_DRESSED) &&
			   e->race >= 1 && e->race <= 8) {
			u16 voice = e->race * VOICE_FACES +
				    e->look[0] % VOICE_FACES;

			monster_sound(VOICE | voice, action);
		}
		return;
	}
}

static void spell_sounds(int number)
{
	static u8 *table;
	static size_t size;
	static int loaded;
	size_t at = 12;
	u32 n;

	if (!loaded) {
		loaded = 1;
		table = read_all(DATA_FILE("spells/sounds.bin"), &size, 0);
		if (table && (size < 12 || memcmp(table, "XS3S0001", 8))) {
			free(table);
			table = NULL;
		}
	}
	if (!table)
		return;
	memcpy(&n, table + 8, 4);
	for (u32 i = 0; i < n && at + 4 <= size; ++i) {
		u16 head[2];

		memcpy(head, table + at, 4);
		at += 4;
		if (head[0] != number) {
			at += head[1] * 8u;
			continue;
		}
		for (u32 k = 0; k < head[1] && at + 8 <= size; ++k, at += 8) {
			u32 s[2];

			memcpy(s, table + at, 8);
			sound_later(s[1], s[0]);
		}
		return;
	}
}

static void play_due_sounds(void)
{
	u64 now = osGetTime();

	for (int i = 0; i < SOUNDS_DUE; ++i)
		if (g_sound_due[i].se && now >= g_sound_due[i].due) {
			effect((int)g_sound_due[i].se);
			g_sound_due[i].se = 0;
		}
}

/*
 * A recorded batch's blending as the PC's: light added, blended, or none
 * (its texture's alpha then not the PC's to use)
 */
static void rfx_blend(u32 flags)
{
	if (flags & RFX_ADDED)
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA,
			       GPU_ONE, GPU_SRC_ALPHA, GPU_ONE);
	else if (flags & RFX_BLENDED)
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA,
			       GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA,
			       GPU_ONE_MINUS_SRC_ALPHA);
	else
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO,
			       GPU_ONE, GPU_ZERO);
}

/*
 * Models whose drawing was recorded from the PC client (a Home Point
 * crystal with its glow, made by tools/fxrec3ds.py into
 * world/<model>.rfx): the recording loops in the model's place. Whether
 * a model has one is looked for once.
 */
#define WORLD_MODELS 4500
#define WORLD_FX_RANGE 40.0f
static u8 g_world_fx[WORLD_MODELS]; /* 0 not looked for, 1 has, 2 not */

static int world_fx(u16 model)
{
	char path[64];
	FILE *f;

	if (model >= WORLD_MODELS)
		return 0;
	if (!g_world_fx[model]) {
		data_path(path, sizeof(path), "world/%u.rfx", model);
		f = io_fopen(path, "rb");
		g_world_fx[model] = f ? 1 : 2;
		if (f)
			fclose(f);
	}
	return g_world_fx[model] == 1;
}

static float distance_to(int i);

/* where each entity is drawn, once it has been placed: see glide() */
static float g_shown[XI_ENTITIES][3];
static u8 g_shown_ok[XI_ENTITIES];
/* the way each is drawn facing: see turn() */
static float g_shown_yaw[XI_ENTITIES];

static void draw_world_fx(const C3D_Mtx *view, u32 *tris)
{
	u64 now = osGetTime();
	int drew = 0;

	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		struct rfx_spell *r;
		C3D_Mtx mv = *view;
		u32 fr;

		if (!e->seen || e->hidden || e->kind != XI_MODEL ||
		    !g_shown_ok[i] || !world_fx(e->model) ||
		    distance_to(i) > WORLD_FX_RANGE)
			continue;
		r = rfx_spell(WORLD_RFX + e->model);
		if (!r || !r->nframes || !r->fps)
			continue;
		fr = (u32)(now * r->fps / 1000u % r->nframes);
		Mtx_Translate(&mv, g_shown[i][0], g_shown[i][1], g_shown[i][2],
			      true);
		for (u32 k = r->first[fr]; k < r->first[fr + 1]; ++k) {
			const struct rfx_batch *x = &r->batch[k];

			rfx_blend(x->flags);
			draw_with(&x->b, r->geo, &mv,
				  x->tex < r->ntex ? &r->tex[x->tex] : NULL,
				  tris);
			drew = 1;
		}
	}
	if (drew)
		set_pass(1);
}

/*
 * A scene area's glows, recorded from the PC client
 * (tools/scenefx3ds.py, world/<5000 + area>.rfx): they loop in the
 * area's own world, from when it was entered. Its titles and logos
 * (world/<6000 + area>.rfx, made with --overlay) hang in front of the
 * camera and play once, from the line of the script that brings them.
 */
#define SCENE_RFX 5000
#define SCENE_OVERLAY 6000
static void draw_scene_fx(const C3D_Mtx *view, u32 *tris, int overlay)
{
	struct rfx_spell *r;
	const float *anchor = g_anchor;
	u64 ms;
	u32 fr;
	C3D_Mtx eye;

	if (!g_event_area)
		return;
	r = rfx_spell(WORLD_RFX + (overlay ? SCENE_OVERLAY : SCENE_RFX) +
		      g_event_area);
	if (!r || !r->nframes || !r->fps)
		return;
	ms = osGetTime() - g_event_area_at;
	if (overlay) {
		if (!g_event_title_at || osGetTime() < g_event_title_at)
			return;
		ms = osGetTime() - g_event_title_at;
	}
	fr = (u32)(ms * r->fps / 1000u);
	if (overlay) {
		if (fr >= r->nframes)
			return;
		Mtx_Identity(&eye);
		view = &eye;
		g_anchor = NULL;
		C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
	} else {
		fr %= r->nframes;
	}
	for (u32 k = r->first[fr]; k < r->first[fr + 1]; ++k) {
		const struct rfx_batch *x = &r->batch[k];

		rfx_blend(x->flags);
		draw_with(&x->b, r->geo, view,
			  x->tex < r->ntex ? &r->tex[x->tex] : NULL, tris);
	}
	g_anchor = anchor;
	set_pass(1);
}

/*
 * Where an entity is drawn (on the ground under the server's word: see
 * glide()), as the PC client puts effects on it; NULL for none
 */
static const float *drawn_place(u32 id)
{
	if (id == g_zone.login->character)
		return g_me;
	for (int i = 0; i < XI_ENTITIES; ++i)
		if (g_zone.entity[i].seen && g_zone.entity[i].id == id)
			return g_shown_ok[i] ? g_shown[i] :
					       g_zone.entity[i].pos;
	return NULL;
}

/* the way an entity is drawn facing into yaw; left alone for none */
static void drawn_yaw(u32 id, float *yaw)
{
	if (id == g_zone.login->character)
		*yaw = g_me_yaw;
	for (int i = 0; i < XI_ENTITIES; ++i)
		if (g_zone.entity[i].seen && g_zone.entity[i].id == id)
			*yaw = g_shown_ok[i] ? g_shown_yaw[i] :
					       g_zone.entity[i].yaw;
}

/*
 * A batch's place in play pl: on the target, or on the line from the
 * caster to it (RFX_ON_LINE), turned as the line runs. The caster's own
 * parts turn with the caster, whose hands they are at.
 */
static void rfx_place(C3D_Mtx *mv, const struct rfx_batch *x,
		      const struct rfx_play *pl)
{
	const float *from = pl->from, *to = pl->at, *org = x->b.org;
	float d[3], cam[3], f, turn = pl->yaw;

	if (!(x->flags & RFX_ON_LINE)) {
		Mtx_Translate(mv, to[0], to[1], to[2], true);
		return;
	}
	f = (float)((x->flags >> 8) & 0xFF) / RFX_LINE_STEPS;
	for (int j = 0; j < 3; ++j)
		d[j] = to[j] - from[j];
	Mtx_Translate(mv, from[0] + f * d[0], from[1] + f * d[1],
		      from[2] + f * d[2], true);
	if (f > 0.0f && d[0] * d[0] + d[2] * d[2] > 0.01f)
		turn = -atan2f(d[2], d[0]);
	if (!(x->flags & RFX_FACES_CAMERA)) {
		Mtx_RotateY(mv, turn, true);
		return;
	}
	/*
	 * the PC's sprites faced its camera, which looked along the line (+x
	 * as recorded): they turn to face ours, the caster's about their own
	 * middle
	 */
	forward(cam);
	if (f > 0.0f) {
		Mtx_RotateY(mv, -atan2f(cam[2], cam[0]), true);
		return;
	}
	Mtx_RotateY(mv, turn, true);
	Mtx_Translate(mv, org[0], 0.0f, org[2], true);
	Mtx_RotateY(mv, -atan2f(cam[2], cam[0]) - turn, true);
	Mtx_Translate(mv, -org[0], 0.0f, -org[2], true);
}

/* whether play pl shows a batch of these flags */
static int rfx_shows(const struct rfx_play *pl, u32 flags)
{
	if ((flags & RFX_OTHERS) && pl->id == pl->caster)
		return 0;
	if (pl->landing)
		return (flags & (RFX_LATER | RFX_EACH | RFX_OTHERS)) != 0;
	return !(flags & RFX_LATER);
}

static void draw_rfx(const C3D_Mtx *view, u32 *tris)
{
	int drew = 0;

	for (int i = 0; i < RFX_PLAYS; ++i) {
		struct rfx_play *pl = &g_rfx_play[i];
		struct rfx_spell *r = pl->s;
		u32 fr;
		C3D_Mtx mv = *view;

		if (!r)
			continue;
		pl->t += g_dt;
		fr = (u32)(pl->t * r->fps);
		if (drawn_place(pl->id))
			memcpy(pl->at, drawn_place(pl->id), sizeof(pl->at));
		if (drawn_place(pl->caster))
			memcpy(pl->from, drawn_place(pl->caster),
			       sizeof(pl->from));
		drawn_yaw(pl->caster, &pl->yaw);
		if (fr >= r->nframes) {
			pl->s = NULL;
			continue;
		}
		for (u32 k = r->first[fr]; k < r->first[fr + 1]; ++k) {
			const struct rfx_batch *x = &r->batch[k];

			if (!rfx_shows(pl, x->flags))
				continue;
			mv = *view;
			rfx_place(&mv, x, pl);
			rfx_blend(x->flags);
			draw_with(&x->b, r->geo, &mv,
				  x->tex < r->ntex ? &r->tex[x->tex] : NULL,
				  tris);
			drew = 1;
		}
	}
	if (drew)
		set_pass(1);
}

/* each flock's birds where they are now */
static void draw_flocks(const C3D_Mtx *view, u32 *tris)
{
	g_fx_time += g_dt;
	for (u32 i = 0; i < g_nflocks; ++i) {
		struct flock *f = &g_flock[i];

		for (u32 r = 0; r < f->nroutes; ++r) {
			for (int k = 0; k < FLOCK_BIRDS && f->length[r] > 0;
			     ++k) {
				float d = fmodf(g_fx_time * FLOCK_SPEED +
							k * f->length[r] /
								FLOCK_BIRDS,
						f->length[r]);
				u32 n = f->npoints[r];
				const float *p = f->route[r];
				C3D_Mtx mv = *view;

				for (u32 s = 0; s < n; ++s) {
					const float *a = p + 3 * s;
					const float *c = p + 3 * ((s + 1) % n);
					float dx = c[0] - a[0];
					float dy = c[1] - a[1];
					float dz = c[2] - a[2];
					float l = sqrtf(dx * dx + dy * dy +
							dz * dz);
					float u;

					if (d > l && s + 1 < n) {
						d -= l;
						continue;
					}
					u = l > 0 ? fminf(1.0f, d / l) : 0;
					Mtx_Translate(&mv, a[0] + dx * u,
						      a[1] + dy * u,
						      a[2] + dz * u, true);
					Mtx_RotateY(&mv, atan2f(-dz, dx), true);
					break;
				}
				draw_with(&f->batch, f->geo, &mv, &f->tex,
					  tris);
			}
		}
	}
}

/*
 * The Mog House's furniture (tools/furniture3ds.py's furniture.pak):
 * each piece installed in a Mog Safe, ours or, when we visit, the
 * host's, where the game puts it (FFXiMain 0x101cc4f0). The pack's head
 * and index are read once, and a piece's model when it is first drawn.
 * The models stay until the room changes, as the GPU may be drawing
 * them: past FURN_MODELS, more pieces are not drawn.
 */
#define FURN_PAK DATA_FILE("furniture.pak")
#define FURN_MODELS 48
/* a ship's hull, read as furniture is, has up to 24 */
#define FURN_TEXTURES 24
#define FURN_CELL 0.6f
#define FURN_LEVEL 0.1f
#define FURN_WALL 1
#define FURN_SURFACE 2
#define FURN_ON_TABLE 4
#define FURN_POT 8
#define FURN_INSTALLED 0x40
#define FURN_UPSTAIRS 1
/* the room whose downstairs wall places are its own */
#define FURN_OWN_WALLS 289
#define MOG_SAFE 1
#define MOG_SAFE2 9
enum { FURN_DOWN, FURN_DOWN_OWN, FURN_UP, FURN_FLOORS };
struct furn_entry {
	u16 item;
	u8 flags, width, depth, skinned;
	u16 height;
	u32 pad, at, size;
} __attribute__((packed));
struct furn_wall {
	float p[3];
	u32 turn;
};
static struct {
	int tried;
	u32 n, nwalls[FURN_FLOORS];
	float middle[2][2];
	struct furn_wall *wall[FURN_FLOORS];
	struct furn_entry *index;
	u8 *head;
} g_furn;
static struct furn_model {
	u16 item;
	u32 ntex, nbatch;
	C3D_Tex tex[FURN_TEXTURES];
	struct pack_batch *batch;
	u8 *geo;
} g_furn_model[FURN_MODELS];
static u32 g_nfurn_models;

static void furn_free(void)
{
	for (u32 i = 0; i < g_nfurn_models; ++i) {
		struct furn_model *m = &g_furn_model[i];

		for (u32 t = 0; t < m->ntex; ++t)
			C3D_TexDelete(&m->tex[t]);
		free(m->batch);
		linearFree(m->geo);
	}
	memset(g_furn_model, 0, sizeof(g_furn_model));
	g_nfurn_models = 0;
}

static int furn_open(void)
{
	FILE *f;
	u32 n[5], size;

	if (g_furn.tried)
		return g_furn.index != NULL;
	g_furn.tried = 1;
	f = fopen(FURN_PAK, "rb");
	if (!f)
		return 0;
	if (fread(n, 4, 2, f) != 2 || memcmp(n, "XF3F0002", 8) ||
	    fread(n, 4, 4, f) != 4) {
		fclose(f);
		return 0;
	}
	size = 16 + (n[1] + n[2] + n[3]) * sizeof(struct furn_wall) +
	       n[0] * sizeof(struct furn_entry);
	g_furn.head = malloc(size);
	if (!g_furn.head || fread(g_furn.head, 1, size, f) != size) {
		free(g_furn.head);
		g_furn.head = NULL;
		fclose(f);
		return 0;
	}
	fclose(f);
	g_furn.n = n[0];
	memcpy(g_furn.nwalls, n + 1, sizeof(g_furn.nwalls));
	memcpy(g_furn.middle, g_furn.head, 16);
	g_furn.wall[FURN_DOWN] = (struct furn_wall *)(g_furn.head + 16);
	g_furn.wall[FURN_DOWN_OWN] = g_furn.wall[FURN_DOWN] + n[1];
	g_furn.wall[FURN_UP] = g_furn.wall[FURN_DOWN_OWN] + n[2];
	g_furn.index = (struct furn_entry *)(g_furn.wall[FURN_UP] + n[3]);
	log_line("furniture: %lu pieces\n", (unsigned long)n[0]);
	return 1;
}

static const struct furn_entry *furn_entry(u16 item)
{
	u32 lo = 0, hi = g_furn.n;

	while (lo < hi) {
		u32 mid = (lo + hi) / 2;

		if (g_furn.index[mid].item == item)
			return &g_furn.index[mid];
		if (g_furn.index[mid].item < item)
			lo = mid + 1;
		else
			hi = mid;
	}
	return NULL;
}

/* a model as furniture.pak has it: its textures, then its batches */
static int furn_read(struct furn_model *m, const u8 *b, u32 size)
{
	u32 at = 8, geo = 0;

	memcpy(&m->ntex, b, 4);
	memcpy(&m->nbatch, b + 4, 4);
	if (m->ntex > FURN_TEXTURES || !m->nbatch)
		return 0;
	for (u32 t = 0; t < m->ntex; ++t) {
		u32 h[5];

		if (at + 20 > size)
			return 0;
		memcpy(h, b + at, 20);
		at += 20;
		if (at + h[4] > size)
			return 0;
		if (h[3] > 1 ?
			    C3D_TexInitMipmap(&m->tex[t], h[1], h[2],
					      h[0] ? GPU_RGBA4 : GPU_RGB565) :
			    C3D_TexInit(&m->tex[t], h[1], h[2],
					h[0] ? GPU_RGBA4 : GPU_RGB565)) {
			u32 room = C3D_TexCalcTotalSize(m->tex[t].size,
							m->tex[t].maxLevel);

			memcpy(m->tex[t].data, b + at,
			       h[4] < room ? h[4] : room);
			C3D_TexFlush(&m->tex[t]);
			C3D_TexSetFilter(&m->tex[t], GPU_LINEAR, GPU_LINEAR);
		}
		at += (h[4] + 3) & ~3u;
	}
	m->batch = calloc(m->nbatch, sizeof(*m->batch));
	if (!m->batch)
		return 0;
	for (u32 k = 0, scan = at; k < m->nbatch; ++k) {
		u32 h[4];

		if (scan + 48 > size)
			return 0;
		memcpy(h, b + scan, 16);
		scan += 48 + 16 * h[2] + ((2 * h[3] + 3) & ~3u);
		geo += 16 * h[2] + ((2 * h[3] + 3) & ~3u);
		if (scan > size)
			return 0;
	}
	m->geo = linearAlloc(geo);
	if (!m->geo)
		return 0;
	geo = 0;
	for (u32 k = 0; k < m->nbatch; ++k) {
		struct pack_batch *p = &m->batch[k];
		u32 h[4], vb, ib;

		memcpy(h, b + at, 16);
		p->tex = h[0];
		p->flags = h[1] & B_ATEST;
		p->verts = h[2];
		p->indices = h[3];
		memcpy(p->org, b + at + 16, 32);
		at += 48;
		vb = 16 * h[2];
		ib = 2 * h[3];
		memcpy(m->geo + geo, b + at, vb + ib);
		p->voff = geo;
		p->ioff = geo + vb;
		at += vb + ((ib + 3) & ~3u);
		geo += vb + ((ib + 3) & ~3u);
	}
	GSPGPU_FlushDataCache(m->geo, geo);
	return 1;
}

/* an item's model, read the first time; NULL for none */
static struct furn_model *furn_model(const struct furn_entry *e)
{
	struct furn_model *m;
	FILE *f;
	u8 *b;
	int ok;

	for (u32 i = 0; i < g_nfurn_models; ++i)
		if (g_furn_model[i].item == e->item)
			return g_furn_model[i].nbatch ? &g_furn_model[i] : NULL;
	if (g_nfurn_models == FURN_MODELS)
		return NULL;
	m = &g_furn_model[g_nfurn_models++];
	m->item = e->item;
	if (!e->size)
		return NULL;
	b = malloc(e->size);
	f = fopen(FURN_PAK, "rb");
	ok = b && f && !fseek(f, (long)e->at, SEEK_SET) &&
	     fread(b, 1, e->size, f) == e->size && furn_read(m, b, e->size);
	if (f)
		fclose(f);
	free(b);
	if (!ok) {
		log_line("furniture: item %u not read\n", e->item);
		m->nbatch = 0;
		return NULL;
	}
	log_line("furniture: item %u, %lu batches\n", e->item,
		 (unsigned long)m->nbatch);
	return m;
}

/*
 * Where an installed piece stands, from its extra data (byte 1: its
 * floor; bytes 6 to 9: its column or wall place, level, row and
 * rotation): mv moved there. 0 when it is on the other floor.
 */
static int furn_place(const struct furn_entry *e, const u8 *ext, C3D_Mtx *mv)
{
	int up = ext[1] & FURN_UPSTAIRS, turn = ext[9] & 3;
	float x, y, z;

	if (!(ext[1] & FURN_INSTALLED) || up != !!g_zone.mog_upstairs)
		return 0;
	if (e->flags & FURN_WALL) {
		int floor = up				      ? FURN_UP :
			    g_zone.mog_room == FURN_OWN_WALLS ? FURN_DOWN_OWN :
								FURN_DOWN;

		if (ext[6] >= g_furn.nwalls[floor])
			return 0;
		x = g_furn.wall[floor][ext[6]].p[0];
		y = g_furn.wall[floor][ext[6]].p[1];
		z = g_furn.wall[floor][ext[6]].p[2];
	} else {
		int w = turn & 1 ? e->depth : e->width;
		int d = turn & 1 ? e->width : e->depth;

		x = ((int)ext[6] - g_furn.middle[up][0] + w * 0.5f) * FURN_CELL;
		y = -(int)ext[7] * FURN_LEVEL;
		z = ((int)ext[8] - g_furn.middle[up][1] + d * 0.5f) * FURN_CELL;
	}
	Mtx_Translate(mv, x, y, z, true);
	Mtx_RotateY(mv, turn * (float)M_PI_2, true);
	return 1;
}

/*
 * The piece the Layout page is placing: where it would go, as its extra
 * data would say, drawn there, blinking, in place of where it stands
 */
static struct {
	int on, changed, row;
	u8 bag, slot;
	u8 ext[XI_ITEM_EXT];
} g_lay;

static void draw_furniture(const C3D_Mtx *view, u32 *tris)
{
	static const u8 safes[] = { MOG_SAFE, MOG_SAFE2 };

	if (!furn_open())
		return;
	for (size_t s = 0; s < ARRAY_SIZE(safes); ++s) {
		for (int k = 1; k < XI_BAG_SLOTS; ++k) {
			const struct xi_item *it = &g_zone.bag[safes[s]][k];
			int placing = g_lay.on && g_lay.bag == safes[s] &&
				      g_lay.slot == k;
			const u8 *ext = placing ? g_lay.ext : it->ext;
			const struct furn_entry *e;
			struct furn_model *m;
			C3D_Mtx mv = *view;

			if (!it->id || !(ext[1] & FURN_INSTALLED) ||
			    (placing && g_frame & 16))
				continue;
			e = furn_entry(it->id);
			if (!e || !furn_place(e, ext, &mv))
				continue;
			m = furn_model(e);
			for (u32 b = 0; m && b < m->nbatch; ++b) {
				const struct pack_batch *p = &m->batch[b];

				draw_with(p, m->geo, &mv,
					  p->tex < m->ntex ? &m->tex[p->tex] :
							     NULL,
					  tris);
			}
		}
	}
}

/*
 * The airships and ferries (tools/ships3ds.py's ships.pak): a ship
 * entity's number picks its model and routes, and its status the route,
 * which ship.c follows. The route starts with the entity's trip; a ship
 * seen less than SHIP_CATCH_UP seconds into it starts when it is seen,
 * as in the PC client (0x100c4480). The models stay until the zone
 * changes, as the GPU may be drawing them.
 */
#define SHIP_PAK DATA_FILE("ships.pak")
#define SHIP_MODELS 2
#define SHIP_RUNS 8
#define SHIP_CATCH_UP 10.0
/* how far a hull reaches from its middle */
#define SHIP_REACH 40.0f
static struct {
	int tried;
	u32 n;
	u32 *index; /* where each ship starts and its size */
} g_ship_pak;
static struct ship_model {
	u16 number;
	u8 *blob;
	struct ship_route route;
	struct furn_model model;
} g_ship[SHIP_MODELS];
static u32 g_nships;
/* when the route of each ship entity in view started */
static struct ship_run {
	int used;
	u16 index;
	u8 status;
	u32 trip;
	double from;
} g_ship_run[SHIP_RUNS];

static void ships_free(void)
{
	for (u32 i = 0; i < g_nships; ++i) {
		struct furn_model *m = &g_ship[i].model;

		for (u32 t = 0; t < m->ntex; ++t)
			C3D_TexDelete(&m->tex[t]);
		free(m->batch);
		linearFree(m->geo);
		free(g_ship[i].blob);
	}
	memset(g_ship, 0, sizeof(g_ship));
	memset(g_ship_run, 0, sizeof(g_ship_run));
	g_nships = 0;
}

static int ships_open(void)
{
	FILE *f;
	u32 n[3];

	if (g_ship_pak.tried)
		return g_ship_pak.index != NULL;
	g_ship_pak.tried = 1;
	f = fopen(SHIP_PAK, "rb");
	if (!f)
		return 0;
	if (fread(n, 4, 3, f) != 3 || memcmp(n, "XS3S0001", 8) || !n[2] ||
	    n[2] > 0x100) {
		fclose(f);
		return 0;
	}
	g_ship_pak.index = malloc(8 * n[2]);
	if (!g_ship_pak.index || fread(g_ship_pak.index, 8, n[2], f) != n[2]) {
		free(g_ship_pak.index);
		g_ship_pak.index = NULL;
		fclose(f);
		return 0;
	}
	fclose(f);
	g_ship_pak.n = n[2];
	log_line("ships: %lu\n", (unsigned long)n[2]);
	return 1;
}

/* a ship's model and routes, read the first time; NULL for none */
static struct ship_model *ship_model(u16 number)
{
	struct ship_model *s;
	u32 at, size, used = 0;
	FILE *f;
	int ok;

	for (u32 i = 0; i < g_nships; ++i)
		if (g_ship[i].number == number)
			return g_ship[i].model.nbatch ? &g_ship[i] : NULL;
	if (g_nships == SHIP_MODELS || !ships_open() || number >= g_ship_pak.n)
		return NULL;
	s = &g_ship[g_nships++];
	s->number = number;
	at = g_ship_pak.index[2 * number];
	size = g_ship_pak.index[2 * number + 1];
	if (!size)
		return NULL;
	s->blob = malloc(size);
	f = fopen(SHIP_PAK, "rb");
	ok = s->blob && f && !fseek(f, (long)at, SEEK_SET) &&
	     fread(s->blob, 1, size, f) == size &&
	     (used = ship_read(&s->route, s->blob, size)) != 0 &&
	     furn_read(&s->model, s->blob + used, size - used);
	if (f)
		fclose(f);
	if (!ok) {
		log_line("ships: ship %u not read\n", number);
		s->model.nbatch = 0;
		return NULL;
	}
	log_line("ships: ship %u, %lu batches\n", number,
		 (unsigned long)s->model.nbatch);
	return s;
}

/* how many ticks into its route entity i is */
static float ship_tick(int i, const struct xi_entity *e, double now)
{
	struct ship_run *r = &g_ship_run[0];

	for (int k = 0; k < SHIP_RUNS; ++k) {
		if (g_ship_run[k].used && g_ship_run[k].index == i) {
			r = &g_ship_run[k];
			break;
		}
		if (!g_ship_run[k].used && r->used)
			r = &g_ship_run[k];
	}
	if (!r->used || r->index != i || r->status != e->status ||
	    r->trip != e->trip_from) {
		r->used = 1;
		r->index = (u16)i;
		r->status = e->status;
		r->trip = e->trip_from;
		r->from = e->trip_from && now - e->trip_from >= SHIP_CATCH_UP ?
				  (double)e->trip_from :
				  now;
	}
	return (float)((now - r->from) * SHIP_TICKS_PER_SECOND);
}

static double vana_now(void);

static void draw_ships(const C3D_Mtx *view, u32 *tris)
{
	double now = vana_now();

	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		float pos[3], heading = e->yaw, tilt = 0.0f, dx, dz;
		int seq = e->status - SHIP_FIRST_STATUS, turned;
		struct ship_model *s;
		C3D_Mtx mv = *view;

		if (!e->seen || !e->ship || seq < 0 || seq >= SHIP_SCHEDULES)
			continue;
		s = ship_model(e->ship - 1);
		if (!s || !ship_pose(&s->route, seq, ship_tick(i, e, now), pos,
				     &heading, &tilt, &turned))
			continue;
		dx = pos[0] - g_pos[0];
		dz = pos[2] - g_pos[2];
		if (dx * dx + dz * dz >
		    (g_far + SHIP_REACH) * (g_far + SHIP_REACH))
			continue;
		if (!(g_frame % 120))
			log_line(
				"SHIPDBG %d st %u trip %lu tick %.0f pos %.1f %.1f %.1f h %.2f t %.2f turned %d yaw %.2f\n",
				i, e->status, (unsigned long)e->trip_from,
				ship_tick(i, e, now), pos[0], pos[1], pos[2],
				heading, tilt, turned, e->yaw);
		Mtx_Translate(&mv, pos[0], pos[1], pos[2], true);
		Mtx_RotateY(&mv, heading, true);
		Mtx_RotateZ(&mv, tilt, true);
		for (u32 b = 0; b < s->model.nbatch; ++b) {
			const struct pack_batch *p = &s->model.batch[b];

			draw_with(p, s->model.geo, &mv,
				  p->tex < s->model.ntex ?
					  &s->model.tex[p->tex] :
					  NULL,
				  tris);
		}
	}
}

/*
 * How much nearer a blended layer is drawn, in depth (1 the near plane):
 * the grass laid on the ground lies on it, and would lose to it by turns
 * as the camera moves. The game biases its blended layers so too.
 */
#define BLEND_BIAS 3e-5f

static void set_pass(int blended)
{
	C3D_DepthMap(true, -1.0f, blended ? BLEND_BIAS : 0.0f);
	if (blended) {
		C3D_DepthTest(true, GPU_GEQUAL, GPU_WRITE_COLOR);
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA,
			       GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA,
			       GPU_ONE_MINUS_SRC_ALPHA);
	} else {
		C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO,
			       GPU_ONE, GPU_ZERO);
	}
}

static void camera(C3D_Mtx *proj, C3D_Mtx *view)
{
	float f[3];
	C3D_FVec eye, at, up;

	forward(f);
	eye = FVec3_New(g_pos[0], g_pos[1], g_pos[2]);
	at = FVec3_New(g_pos[0] + f[0], g_pos[1] + f[1], g_pos[2] + f[2]);
	up = FVec3_New(0.0f, g_up, 0.0f);
	Mtx_LookAt(view, eye, at, up, true);
	/*
	 * Turned to stand FFXI's -y up, the view is the game's in a mirror:
	 * its across is turned back, so +x (east) shows on the right of a
	 * camera looking north, as the game shows it
	 */
	if (g_up < 0.0f)
		for (int k = 0; k < 4; ++k)
			view->r[0].c[k] = -view->r[0].c[k];
	Mtx_PerspTilt(proj, C3D_AngleFromDegrees(g_fov), C3D_AspectRatioTop,
		      0.5f, g_far, true);
}

/*
 * The 3D slider. Past 0, the top screen shows each eye its own picture,
 * so the world is drawn twice. The eyes meet at our character, which
 * stays at the screen while the world goes in behind. Both eyes'
 * triangles count against fit_budget(), so the draw distance shrinks to
 * pay for the second. docs/platforms/3ds.md, "Stereoscopic 3D", has the
 * costs.
 */
#define EYES_APART 0.3f /* units between the eyes with the slider full up */
#define FOCUS_LEAST 1.5f
static C3D_RenderTarget *g_right;
static int g_3d_on;
static aptHookCookie g_apt_hook;

/*
 * HOME suspends us: the HOME Menu crashed taking the screens in 3D, so
 * a 2D frame goes up first. eyes() turns 3D on again after.
 */
static void on_apt(APT_HookType hook, void *param)
{
	(void)param;
	if (hook != APTHOOK_ONSUSPEND || !g_3d_on)
		return;
	gfxSet3D(false);
	C3D_RenderTargetSetOutput(NULL, GFX_TOP, GFX_RIGHT, 0);
	gfxScreenSwapBuffers(GFX_TOP, false);
	g_3d_on = 0;
	log_line("3d off for the HOME Menu\n");
}

static int eyes(C3D_Mtx *left, C3D_Mtx *right)
{
	static float logged;
	float slider = osGet3DSliderState(), d = 0.0f, focus;

	for (int i = 0; i < 3; ++i)
		d += (g_me[i] - g_pos[i]) * (g_me[i] - g_pos[i]);
	/* each change logged, so the log's frame rates read with or without */
	/*
	 * The right eye's target is linked to the screen only while 3D is
	 * on. The HOME Menu crashed on HOME with it linked and 3D off.
	 */
	if (slider <= 0.0f || !g_right) {
		if (g_3d_on) {
			gfxSet3D(false);
			C3D_RenderTargetSetOutput(NULL, GFX_TOP, GFX_RIGHT, 0);
			log_line("3d off\n");
		}
		g_3d_on = 0;
		return 0;
	}
	if (!g_3d_on || fabsf(slider - logged) >= 0.1f) {
		log_line("3d %s, slider %.2f\n", g_3d_on ? "slider" : "on",
			 slider);
		logged = slider;
	}
	if (!g_3d_on) {
		C3D_RenderTargetSetOutput(g_right, GFX_TOP, GFX_RIGHT,
					  DISPLAY_TRANSFER_FLAGS);
		gfxSet3D(true);
	}
	g_3d_on = 1;
	focus = fmaxf(FOCUS_LEAST, sqrtf(d));
	Mtx_PerspStereoTilt(left, C3D_AngleFromDegrees(g_fov),
			    C3D_AspectRatioTop, 0.5f, g_far,
			    -slider * EYES_APART, focus, true);
	Mtx_PerspStereoTilt(right, C3D_AngleFromDegrees(g_fov),
			    C3D_AspectRatioTop, 0.5f, g_far,
			    slider * EYES_APART, focus, true);
	return 1;
}

/*
 * The GPU draws about 6000 of the zone's triangles a millisecond. Past
 * TRI_BUDGET a frame, or when a frame needs more than FRAME_LATE ms
 * and so would miss 30 a second, the far models' distance and the draw
 * distance shrink by g_scale. A late frame counts once LATE_RUN more
 * have been late than in time, so that a hitch, as a file being read,
 * changes nothing. For a late GPU (perf_gpu_need_ms()) they shrink more
 * slowly, as its time comes a few frames after, and not past
 * GPU_SCALE_MIN, up to which they grow whatever its time: what fills the
 * screen near us costs as much however short the distance. The characters'
 * distance (g_char_far) shrinks with it, to CHAR_SCALE_MIN, and never below
 * GEAR_ALWAYS. All grow back slowly, once every frame for SCALE_CALM_MS has
 * had room: growing as soon as there was room made the edge of the world
 * come and go every few frames. The cells are still read out to the full
 * distance.
 */
#define TRI_BUDGET 110000
#define FRAME_LATE 32.0f
#define FRAME_ROOM 28.0f
#define SCALE_MIN 0.3f
#define GPU_SCALE_MIN 0.6f
#define CHAR_SCALE_MIN 0.6f
#define SCALE_CALM_MS 2000
#define LATE_RUN 4
static float g_scale = 1.0f;

static void fit_budget(u32 tris, float need, float gpu)
{
	static u64 calm_from;
	static int late;
	u64 now = osGetTime();
	float most = gpu < FRAME_ROOM ? 1.0f : GPU_SCALE_MIN;
	int hitch = need > FRAME_LATE;

	if (hitch && late < LATE_RUN)
		++late;
	else if (!hitch && late > 0)
		--late;
	if (tris > TRI_BUDGET || late == LATE_RUN) {
		g_scale = fmaxf(SCALE_MIN, g_scale * 0.93f);
		calm_from = now;
	} else if (gpu > FRAME_LATE && g_scale > GPU_SCALE_MIN) {
		g_scale = fmaxf(GPU_SCALE_MIN, g_scale * 0.98f);
		calm_from = now;
	} else if (tris >= TRI_BUDGET * 4 / 5 || g_scale >= most ||
		   (need >= FRAME_ROOM && !hitch)) {
		calm_from = now;
	} else if (!hitch && now - calm_from >= SCALE_CALM_MS) {
		g_scale = fminf(most, g_scale * 1.01f);
	}
	gear_reach(fmaxf(CHAR_SCALE_MIN, g_scale), g_char_far,
		   tanf(g_fov * (float)M_PI / 360.0f) /
			   tanf(FOV_DEGREES * (float)M_PI / 360.0f));
}

static void standins(const C3D_Mtx *view);

/*
 * A door's leaves turn on their hinges as the server opens it (status 8)
 * and shuts it: its entity is the one between them. A leaf turns
 * DOOR_OPEN in DOOR_SECONDS.
 */
#define DOOR_OPEN 1.5707963f
#define DOOR_SECONDS 0.6f
#define DOOR_OPENED 8
#define LEAF_REACH 2.0f

/*
 * A lift ("@up" or "@dn") goes between the floor it rests at, its
 * hinge's height, and its other floor, door->turn away, as its entity's
 * trip says: over trip_secs from trip_from, status 10 takes an "@up"
 * lift up and an "@dn" lift down, status 11 the other way. Its
 * g_door_angle is how far it is from where it rests, and it carries
 * what stands within LIFT_HALF of it.
 */
#define LIFT_UP 10
#define LIFT_DOWN 11
#define LIFT_HALF 2.8f
static double vana_now(void);

static int is_lift(const struct pack_door *door)
{
	return door->tag[0] == '@';
}

static float lift_offset(const struct pack_door *door, float was)
{
	float top = fminf(0.0f, door->turn), bottom = fmaxf(0.0f, door->turn);
	float p, from, to;

	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		float dx = e->pos[0] - door->hinge[0];
		float dz = e->pos[2] - door->hinge[2];

		if (!e->seen || dx * dx + dz * dz > LIFT_HALF * LIFT_HALF ||
		    (e->status != LIFT_UP && e->status != LIFT_DOWN) ||
		    !e->trip_secs)
			continue;
		p = (float)((vana_now() - e->trip_from) / e->trip_secs);
		p = fminf(1.0f, fmaxf(0.0f, p));
		/* up is -y */
		to = (e->status == LIFT_UP) == (door->tag[1] == 'u') ? top :
								       bottom;
		from = to == top ? bottom : top;
		return from + (to - from) * p;
	}
	return was;
}

static int in_lift(const struct pack_door *door, float x, float z)
{
	return fabsf(x - door->hinge[0]) < LIFT_HALF &&
	       fabsf(z - door->hinge[2]) < LIFT_HALF;
}

/* the floor of a lift at x, z within a step of y, in *h */
static int lift_floor(float x, float y, float z, float *h)
{
	for (u32 d = 0; d < g_ndoor; ++d) {
		const struct pack_door *door = &g_doors[d];
		float f = door->hinge[1] + g_door_angle[d];

		if (is_lift(door) && in_lift(door, x, z) &&
		    fabsf(y - f) <= MAX_STEP) {
			*h = f;
			return 1;
		}
	}
	return 0;
}

/* each lift to where its trip has it, and us with it when we ride */
static void move_lifts(void)
{
	for (u32 d = 0; d < g_ndoor; ++d) {
		const struct pack_door *door = &g_doors[d];
		float was = g_door_angle[d], f;

		if (!is_lift(door))
			continue;
		g_door_angle[d] = lift_offset(door, was);
		f = door->hinge[1] + was;
		if (g_door_angle[d] != was && in_lift(door, g_me[0], g_me[2]) &&
		    fabsf(g_me[1] - f) <= MAX_STEP) {
			g_me[1] += g_door_angle[d] - was;
			g_zone.pos[1] = g_me[1];
		}
	}
}

static void draw_doors(const C3D_Mtx *view, int pass, u32 *tris)
{
	if (!pass)
		move_lifts();
	for (u32 d = 0; d < g_ndoor; ++d) {
		const struct pack_door *door = &g_doors[d];
		const float *h = door->hinge;
		float *a = &g_door_angle[d], dx, dz;
		int open = 0;
		C3D_Mtx mv = *view;

		if (is_lift(door)) {
			dx = h[0] - g_pos[0];
			dz = h[2] - g_pos[2];
			if (dx * dx + dz * dz > g_far * g_far)
				continue;
			Mtx_Translate(&mv, 0.0f, *a, 0.0f, true);
			for (u32 k = 0; k < door->count; ++k) {
				const struct pack_batch *b =
					&g_batches[door->first + k];

				if (!(b->flags & B_BLEND) == !pass)
					draw_batch(b, g_door_mem - g_door_lo,
						   &mv, tris);
			}
			continue;
		}
		for (int i = 0; i < XI_ENTITIES && !pass; ++i) {
			const struct xi_entity *e = &g_zone.entity[i];

			if (!e->seen || e->kind != XI_OTHER ||
			    fabsf(e->pos[1] - h[1]) > 3.0f)
				continue;
			dx = e->pos[0] - h[0];
			dz = e->pos[2] - h[2];
			if (dx * dx + dz * dz < LEAF_REACH * LEAF_REACH) {
				open = e->status == DOOR_OPENED;
				break;
			}
		}
		if (!pass) {
			float step = g_dt * DOOR_OPEN / DOOR_SECONDS;

			*a = open ? fminf(DOOR_OPEN, *a + step) :
				    fmaxf(0.0f, *a - step);
		}
		dx = h[0] - g_pos[0];
		dz = h[2] - g_pos[2];
		if (dx * dx + dz * dz > g_far * g_far)
			continue;
		Mtx_Translate(&mv, h[0], h[1], h[2], true);
		Mtx_RotateY(&mv, door->turn * *a, true);
		Mtx_Translate(&mv, -h[0], -h[1], -h[2], true);
		area_turn(door->turn * *a);
		for (u32 k = 0; k < door->count; ++k) {
			const struct pack_batch *b =
				&g_batches[door->first + k];

			if (!(b->flags & B_BLEND) != !pass)
				continue;
			draw_batch(b, g_door_mem - g_door_lo, &mv, tris);
		}
		area_turn(0.0f);
	}
}

/*
 * How many times faster than the game's Vana'diel's time runs here
 * (xizone.cfg's time_speed, 1 but to test the sky by)
 */
static int g_time_speed = 1;

/* Earth seconds from Vana'diel's epoch, as the server last told them */
static double vana_now(void)
{
	return g_zone.vana_seconds +
	       (double)(xi_ms() - g_zone.vana_ms) / 1000.0 * g_time_speed;
}

/* Vana'diel's hour, 0 to 24: an hour is 144 Earth seconds from its epoch */
/* the hour of the world's light: an event's own, else the clock's */
static float vana_hour(void)
{
	if (ev_hour() >= 0)
		return (float)(ev_hour() % 24);
	return (float)fmod(vana_now() / 144.0, 24.0);
}

static u8 mix(unsigned int a, unsigned int b, int shift, float k)
{
	int x = a >> shift & 0xFF, y = b >> shift & 0xFF;

	return (u8)(x + (y - x) * k);
}

/* the sky's colour up of the way overhead (0 at the horizon, 1 above) */
static u32 sky_colour(const unsigned int *c, const float *h, float up)
{
	unsigned int a = c[0], b = c[0];
	float k = 0.0f;

	for (int i = 0; i + 1 < SKY_COLOURS; ++i) {
		if (up < h[i])
			break;
		a = c[i];
		b = c[i + 1];
		k = h[i + 1] > h[i] ? (up - h[i]) / (h[i + 1] - h[i]) : 1.0f;
	}
	k = fminf(1.0f, k);
	return C2D_Color32(mix(a, b, 16, k), mix(a, b, 8, k), mix(a, b, 0, k),
			   255);
}

/*
 * The sky behind the zone, in bands across the screen: each row looks
 * as far up as the camera's pitch and its place on the screen make it
 * (55 degrees from the top row to the bottom). Nothing is written to
 * the depth buffer, so the zone draws over it all.
 */
#define SKY_BANDS 16

/*
 * A zone file's weather folders by the weather's number (0x00A, 0x057),
 * as the client names them (FFXiMain's table of 20 four-letter names)
 */
static const char *const g_weather_folder[] = {
	"fine", "suny", "clod", "mist", "dryw", "heat", "rain",
	"squl", "dust", "sand", "wind", "stom", "snow", "bliz",
	"thdr", "bolt", "aura", "ligt", "fogd", "dark",
};

/*
 * the zone's weather folder, or fine weather's when it has none. A scene's
 * area has the weather of the place it was made for, not of the zone we
 * stand in.
 */
static const char *weather_folder(void)
{
	int w = ev_weather() >= 0 ? ev_weather() : g_zone.weather;

	if (ev_weather() < 0 && g_event_area)
		return "aura";

	return (u32)w < ARRAY_SIZE(g_weather_folder) ? g_weather_folder[w] :
						       "fine";
}

static int sky_now(unsigned int c[SKY_COLOURS], float h[SKY_COLOURS])
{
	return sky_at(vana_hour(), weather_folder(), c, h) ||
	       sky_at(vana_hour(), "fine", c, h);
}

static int light_now(struct sky_light *light)
{
	return sky_lighting(vana_hour(), weather_folder(), light) ||
	       sky_lighting(vana_hour(), "fine", light);
}

/* the dusk of the opening's void, which the area's sky file lacks */
static void scene_sky(unsigned int c[SKY_COLOURS])
{
	for (int k = 0; k < SKY_COLOURS; ++k) {
		unsigned int r = 0x2C - 6 * k / SKY_COLOURS;
		unsigned int g = 0x30 - 8 * k / SKY_COLOURS;
		unsigned int b = 0x4C - 10 * k / SKY_COLOURS;

		c[k] = r << 16 | g << 8 | b;
	}
}

static void sky(C3D_RenderTarget *target)
{
	unsigned int c[SKY_COLOURS];
	float h[SKY_COLOURS], half = tanf(C3D_AngleFromDegrees(g_fov / 2));
	float band = 240.0f / SKY_BANDS;

	if (!g_zone.vana_ms || !sky_now(c, h))
		return;
	if (g_event_area == 541)
		scene_sky(c);
	C2D_Prepare();
	C2D_SceneBegin(target);
	C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
	for (int k = 0; k < SKY_BANDS; ++k) {
		float y0 = k * band, y1 = y0 + band;
		float e0 = g_pitch + atanf((120.0f - y0) / 120.0f * half);
		float e1 = g_pitch + atanf((120.0f - y1) / 120.0f * half);
		u32 top = sky_colour(c, h, e0 / 1.5707963f);
		u32 bottom = sky_colour(c, h, e1 / 1.5707963f);

		C2D_DrawRectangle(0.0f, y0, 0.0f, 400.0f, band, top, top,
				  bottom, bottom);
	}
	C2D_Flush();
	C3D_BindProgram(&g_prog);
	set_attributes();
	for (int i = 1; i < 6; ++i)
		C3D_TexEnvInit(C3D_GetTexEnv(i));
}

/*
 * The zone's clouds, sun and moon (tools/sky3ds.py's <zone>.skx): two
 * cloud layers, each a flat grid over the camera that fades to nothing at
 * its edge, its texture drifting; the sun's glow and the moon (its phase
 * a cell of the atlas) facing the camera where they stand in the sky.
 * All of it is drawn small, inside the draw distance, before the zone
 * (zone_sky): following the camera, it looks as far away as the game's.
 */
enum { SKY_CLOUDS, SKY_HIGH, SKY_MOON, SKY_SUN, SKY_TEXTURES };
#define SKY_GRID 8
#define SKY_GRID_VERTS ((SKY_GRID + 1) * (SKY_GRID + 1))
#define SKY_GRID_INDICES (SKY_GRID * SKY_GRID * 6)
#define SKY_QUAD_AT (SKY_GRID_VERTS * 16 + SKY_GRID_INDICES * 2)
#define SKY_GEO_BYTES (SKY_QUAD_AT + 4 * 16 + 6 * 2)
#define MOON_CYCLE_DAYS 84
#define VANA_DAY_SECONDS (144.0 * 24.0)
static C3D_Tex g_sky_tex[SKY_TEXTURES];
static int g_sky_have[SKY_TEXTURES];
static u8 g_moon_cells[16], g_nmoon_cells;
static u8 *g_sky_geo;
static int g_sky_bright = -1;

/* the zone's sky pictures; the last zone's buried for the GPU's sake */
static void sky_images_zone(int zone)
{
	char path[64];
	size_t size = 0, at = 8;
	u8 *f;

	for (int i = 0; i < SKY_TEXTURES; ++i) {
		if (g_sky_have[i])
			fx_bury(&g_sky_tex[i], NULL);
		g_sky_have[i] = 0;
	}
	g_nmoon_cells = 0;
	data_path(path, sizeof(path), "zones/%d.skx", zone);
	f = read_all(path, &size, 0);
	if (!f || size < 8 || memcmp(f, "XK3S0001", 8)) {
		free(f);
		return;
	}
	for (int i = 0; i < SKY_TEXTURES && at + 16 <= size; ++i) {
		u32 h[4];

		memcpy(h, f + at, 16);
		at += 16;
		if (at + h[3] > size)
			break;
		if (h[1] && h[2] &&
		    C3D_TexInit(&g_sky_tex[i], h[1], h[2],
				h[0] ? GPU_RGBA4 : GPU_RGB565)) {
			memcpy(g_sky_tex[i].data, f + at,
			       h[3] < g_sky_tex[i].size ? h[3] :
							  g_sky_tex[i].size);
			C3D_TexFlush(&g_sky_tex[i]);
			C3D_TexSetFilter(&g_sky_tex[i], GPU_LINEAR, GPU_LINEAR);
			g_sky_have[i] = 1;
		}
		at += h[3];
	}
	if (at < size && f[at] <= sizeof(g_moon_cells) &&
	    at + 1 + f[at] <= size) {
		g_nmoon_cells = f[at];
		memcpy(g_moon_cells, f + at + 1, g_nmoon_cells);
	}
	free(f);
}

static void sky_vertex(u8 *v, int x, int y, int z, int u, int w, u8 a)
{
	s16 p[6] = { (s16)x, (s16)y, (s16)z, 0, (s16)u, (s16)w };

	memcpy(v, p, 12);
	v[12] = v[13] = v[14] = 255;
	v[15] = a;
}

/* the cloud grid (over -1 to 1, its alpha 0 at the edge) and a quad */
static int sky_geometry(void)
{
	u16 *ix;

	if (g_sky_geo)
		return 1;
	g_sky_geo = linearAlloc(SKY_GEO_BYTES);
	if (!g_sky_geo)
		return 0;
	for (int j = 0; j <= SKY_GRID; ++j)
		for (int i = 0; i <= SKY_GRID; ++i) {
			float x = 2.0f * i / SKY_GRID - 1.0f;
			float z = 2.0f * j / SKY_GRID - 1.0f;
			float r = sqrtf(x * x + z * z);
			float a = r < 1.0f ? 1.0f - r : 0.0f;

			sky_vertex(g_sky_geo + 16 * (j * (SKY_GRID + 1) + i),
				   (int)(x * 32767), 0, (int)(z * 32767),
				   (int)(x * 32767), (int)(z * 32767),
				   (u8)(a * a * 255));
		}
	ix = (u16 *)(g_sky_geo + SKY_GRID_VERTS * 16);
	for (int j = 0; j < SKY_GRID; ++j)
		for (int i = 0; i < SKY_GRID; ++i) {
			u16 k = (u16)(j * (SKY_GRID + 1) + i);

			*ix++ = k;
			*ix++ = k + 1;
			*ix++ = k + SKY_GRID + 1;
			*ix++ = k + 1;
			*ix++ = k + SKY_GRID + 2;
			*ix++ = k + SKY_GRID + 1;
		}
	/* the quad: up on the screen is v 0, as D3D's */
	sky_vertex(g_sky_geo + SKY_QUAD_AT, -32767, 32767, 0, 0, 0, 255);
	sky_vertex(g_sky_geo + SKY_QUAD_AT + 16, 32767, 32767, 0, 32767, 0,
		   255);
	sky_vertex(g_sky_geo + SKY_QUAD_AT + 32, 32767, -32767, 0, 32767, 32767,
		   255);
	sky_vertex(g_sky_geo + SKY_QUAD_AT + 48, -32767, -32767, 0, 0, 32767,
		   255);
	ix = (u16 *)(g_sky_geo + SKY_QUAD_AT + 64);
	ix[0] = 0;
	ix[1] = 1;
	ix[2] = 2;
	ix[3] = 0;
	ix[4] = 2;
	ix[5] = 3;
	GSPGPU_FlushDataCache(g_sky_geo, SKY_GEO_BYTES);
	return 1;
}

/* the clouds' light: day, night, and dawn and dusk between (16ths) */
static int sky_brightness(float hour)
{
	float k = hour < 5.0f || hour > 19.0f ? 0.3f :
		  hour < 7.0f		      ? 0.3f + 0.35f * (hour - 5.0f) :
		  hour > 17.0f		      ? 1.0f - 0.35f * (hour - 17.0f) :
						1.0f;

	return (int)(k * 16.0f);
}

/* the grid's colour as the light: made again when it changes */
static void sky_light(int bright)
{
	u8 c = (u8)(bright * 255 / 16);

	if (bright == g_sky_bright)
		return;
	g_sky_bright = bright;
	for (int k = 0; k < SKY_GRID_VERTS; ++k)
		g_sky_geo[16 * k + 12] = g_sky_geo[16 * k + 13] =
			g_sky_geo[16 * k + 14] = c;
	GSPGPU_FlushDataCache(g_sky_geo, SKY_GRID_VERTS * 16);
}

static void cloud_layer(const C3D_Mtx *view, C3D_Tex *tex, float radius,
			float height, float repeat, float drift)
{
	struct pack_batch b = { 0 };
	u32 tris = 0;
	float tile = radius / repeat;

	b.flags = B_VALPHA;
	b.verts = SKY_GRID_VERTS;
	b.indices = SKY_GRID_INDICES;
	b.ioff = SKY_GRID_VERTS * 16;
	b.org[0] = g_pos[0];
	b.org[1] = g_pos[1] + g_up * height;
	b.org[2] = g_pos[2];
	b.scale = radius / 32767.0f;
	/* the texture held to the ground as we walk, and drifting */
	b.uvs[0] = b.uvs[1] = repeat / 32767.0f;
	b.uvo[0] = fmodf(g_pos[0] / tile + drift, 1.0f);
	b.uvo[1] = fmodf(g_pos[2] / tile, 1.0f);
	draw_with(&b, g_sky_geo, view, tex, &tris);
}

/* a sprite of tex's u0, v0 (a size of it wide) at world point at */
static void sky_sprite(const float at[3], float size, C3D_Tex *tex, float u0,
		       float v0, float part, const C3D_Mtx *view)
{
	struct pack_batch b = { 0 };
	C3D_FVec p =
		Mtx_MultiplyFVec4(view, FVec4_New(at[0], at[1], at[2], 1.0f));
	C3D_Mtx place;
	u32 tris = 0;

	/* the view looks down +z (Mtx_LookAt's left-handed) */
	if (p.z < 0.5f)
		return;
	Mtx_Identity(&place);
	Mtx_Translate(&place, p.x, p.y, p.z, true);
	b.flags = B_VALPHA | B_CLAMP;
	b.verts = 4;
	b.indices = 6;
	b.voff = SKY_QUAD_AT;
	b.ioff = SKY_QUAD_AT + 64;
	b.scale = size / 32767.0f;
	b.uvs[0] = b.uvs[1] = part / 32767.0f;
	b.uvo[0] = u0;
	b.uvo[1] = v0;
	draw_with(&b, g_sky_geo, &place, tex, &tris);
}

/*
 * Clouds, then the sun's glow (light added) and the moon. The sun rises
 * in the east at 6:00, is highest at noon a little to the south, and
 * sets at 18:00; the moon is across the sky from it, its phase by the
 * Vana'diel day (an 84-day cycle of 12 phases, the first new: FFXiMain
 * 0x10103cb0).
 */
/*
 * The hour's light (sky_lighting()): the world's tint and the characters' in
 * the combiner's second stage, and the fog, the GPU's own, as the zone's
 * file gives it. The fog also thickens to whole from FOG_EDGE of the draw
 * distance to its end, where the world stops being drawn.
 */
#define FOG_EDGE 0.8f
/*
 * A cell drawn last frame is drawn until CELL_KEEP times the draw
 * distance, and one is drawn with its far models until it comes within
 * the far models' distance, so that a cell at either edge does not flip
 * from frame to frame
 */
#define CELL_KEEP 1.1f
#define NO_TINT 0xFFFFFFu
static struct sky_light g_light;
static int g_lit; /* g_light is this frame's */
static C3D_FogLut g_fog_lut;
/*
 * 1 once g_fog_lut is in the GPU. Each bind writes the whole table into
 * the GPU, and on the console the triangles still being drawn then read
 * it half written and come out wholly fogged. So it is written once a
 * frame, at its first fog, while only the sky is being drawn.
 */
static int g_fog_sent;
/* the fog's start, end and the reach it fades at */
static float g_fog_made[3] = { -1.0f, -1.0f, -1.0f };

/*
 * The draw distance (render()): the fog is whole there, so a cell that
 * comes or goes at it shows only as the fog's colour
 */
static float world_reach(void)
{
	return fminf(g_far * g_scale, g_cell_cap);
}

/* 0xRRGGBB as the GPU's constants take it, 0xAABBGGRR */
static u32 abgr_of(u32 rgb)
{
	return 0xFF000000u | (rgb & 0xFF) << 16 | (rgb & 0xFF00) |
	       (rgb >> 16 & 0xFF);
}

/* what is drawn next, times rgb (NO_TINT: as it is) */
static void tint(u32 rgb)
{
	C3D_TexEnv *e = C3D_GetTexEnv(1);

	C3D_TexEnvInit(e);
	if (!g_lit || rgb == NO_TINT)
		return;
	C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, 0);
	C3D_TexEnvFunc(e, C3D_RGB, GPU_MODULATE);
	/* 0xFF is twice the light: the game lights above the textures' own */
	C3D_TexEnvScale(e, C3D_RGB, GPU_TEVSCALE_2);
	C3D_TexEnvColor(e, abgr_of(rgb));
}

static void fog(int on)
{
	float start = g_light.fog_start, end = g_light.fog_end;
	float reach = world_reach();

	if (!on || !g_lit) {
		C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
		return;
	}
	if (fabsf(start - g_fog_made[0]) > 0.5f ||
	    fabsf(end - g_fog_made[1]) > 0.5f ||
	    fabsf(reach - g_fog_made[2]) > 0.5f) {
		float data[256];

		/* as citro3d's FogLut_Exp, by distance: 1 clear, 0 fog */
		for (int i = 0; i <= 128; ++i) {
			float x = FogLut_CalcZ(i / 128.0f, 0.5f, g_far);
			float game = end > start ? (end - x) / (end - start) :
						   1.0f;
			float edge = (reach - x) / (reach * (1.0f - FOG_EDGE));
			float v = fminf(1.0f, fmaxf(0.0f, fminf(game, edge)));

			if (i < 128)
				data[i] = v;
			if (i > 0)
				data[i + 127] = v - data[i - 1];
		}
		FogLut_FromArray(&g_fog_lut, data);
		g_fog_made[0] = start;
		g_fog_made[1] = end;
		g_fog_made[2] = reach;
		g_fog_sent = 0;
	}
	C3D_FogGasMode(GPU_FOG, GPU_PLAIN_DENSITY, false);
	C3D_FogColor(abgr_of(g_light.fog));
	if (!g_fog_sent)
		C3D_FogLutBind(&g_fog_lut);
	g_fog_sent = 1;
}

/*
 * The characters' light, from the sun or the moon where sky_extras()
 * places them, or from above where there is no sky. The game lights
 * them so too. The light's share (its strength) is set by eye.
 */
#define SUN_SHARE 0.35f
#define MOON_SHARE 0.25f
/* the light's direction in at, and its share as gear_light() takes it */
static float people_light_from(float at[3])
{
	float height = sinf((vana_hour() - 6.0f) / 12.0f * 3.14159265f);
	float share = MOON_SHARE;
	unsigned int c[SKY_COLOURS];
	float h[SKY_COLOURS];

	at[0] = 0.3f;
	at[1] = g_up;
	at[2] = -0.4f;
	if (g_zone.vana_ms && sky_now(c, h)) {
		/*
		 * near the horizon the light turns to the south, so that it
		 * does not jump from the setting sun to the rising moon
		 */
		float full = fminf(1.0f, 4.0f * fabsf(height));
		float across =
			cosf((vana_hour() - 6.0f) / 12.0f * 3.14159265f);

		at[0] = (height < 0.0f ? -across : across) * full;
		at[1] = g_up * (0.4f + 0.6f * fabsf(height));
		at[2] = -0.8f;
		if (height > 0.0f)
			share += (SUN_SHARE - MOON_SHARE) * full;
	}
	return share;
}

/* the zone's cells and doors, drawn next, lit as the characters are */
static void area_light(void)
{
	float len;

	if (!g_area_shade)
		return;
	g_area_share = people_light_from(g_area_to);
	len = sqrtf(g_area_to[0] * g_area_to[0] + g_area_to[1] * g_area_to[1] +
		    g_area_to[2] * g_area_to[2]);
	for (int i = 0; i < 3; ++i)
		g_area_to[i] /= len;
	area_turn(0.0f);
}

static void area_light_end(void)
{
	g_area_share = 0.0f;
	area_lit(0);
}

static void people_light(void)
{
	float at[3], colour[3], share;

	if (!g_char_shade) {
		gear_light(NULL, 0.0f, NULL);
		return;
	}
	for (int i = 0; i < 3; ++i)
		colour[i] = g_lit ? (float)(g_light.people >> (16 - 8 * i) &
					    0xFF) / 127.5f :
				    1.0f;
	share = people_light_from(at);
	gear_light(at, share, colour);
}

/*
 * Who gets a shadow this frame. Those drawn as bodies are the first to go
 * as the frame gets late (g_scale), but for ours. In 3D each is drawn
 * twice, so fewer are.
 */
#define SHADOW_BODIES 4
#define SHADOW_ROOM 0.5f

static void step_shadows(void)
{
	float room = (g_scale - SHADOW_ROOM) / (1.0f - SHADOW_ROOM);
	struct shadow_view v = { .up = g_up, .mode = g_shadows };

	memcpy(v.eye, g_pos, sizeof(v.eye));
	people_light_from(v.light);
	v.me = g_zone.login ? g_zone.login->character : 0;
	if (room > 0.0f) {
		v.others = (int)ceilf(SHADOW_BODIES * room);
		if (g_3d_on)
			v.others /= 2;
		if (g_target >= 0)
			v.target = g_zone.entity[g_target].id;
	}
	shadows_step(&v);
}

/*
 * The shadows, on the ground drawn before them and under the characters
 * drawn after. They are brought SHADOW_PULL nearer the eye, which moves
 * them on no pixel, as the ground drawn lies a little off the one walked
 * on.
 */
#define SHADOW_PULL 0.99f

static void draw_shadows(const C3D_Mtx *proj, const C3D_Mtx *view, u32 *tris)
{
	struct shadow_quads q;
	C3D_Mtx pull, pulled;

	if (!g_shadows)
		return;
	Mtx_Identity(&pull);
	Mtx_Scale(&pull, SHADOW_PULL, SHADOW_PULL, SHADOW_PULL);
	Mtx_Multiply(&pulled, &pull, view);
	set_pass(1);
	tint(NO_TINT);
	if (shadows_quads(&q)) {
		struct pack_batch b = {
			.flags = B_VALPHA | B_CLAMP,
			.verts = 4 * q.count,
			.indices = 6 * q.count,
			.ioff = q.ioff,
			.org = { q.org[0], q.org[1], q.org[2] },
			.scale = q.scale,
			.uvs = { 0.5f / 32767.0f, 0.5f / 32767.0f },
			.uvo = { 0.5f, 0.5f },
		};

		draw_with(&b, q.geo, &pulled, q.tex, tris);
	}
	shadows_bodies(proj, &pulled, &g_cdraws, &g_ctris);
	set_pass(0);
}

#define CLOUD_SPEED 3.0

static void sky_extras(const C3D_Mtx *view)
{
	float hour = vana_hour(), d = g_far * 0.7f;
	double seconds;
	float sun = (hour - 6.0f) / 12.0f * 3.14159265f;
	double day = vana_now() / VANA_DAY_SECONDS;
	int phase = (int)fmod(day, MOON_CYCLE_DAYS) * 12 / MOON_CYCLE_DAYS;

	if (!g_zone.vana_ms || !sky_geometry())
		return;
	sky_light(sky_brightness(hour));
	C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA,
		       GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA,
		       GPU_ONE_MINUS_SRC_ALPHA);
	for (int side = 0; side < 2; ++side) {
		float a = side ? sun + 3.14159265f : sun;
		float up = sinf(a), at[3];
		int cell = side && phase > 0 && phase <= g_nmoon_cells ?
				   g_moon_cells[phase - 1] :
				   -1;

		if (up < -0.05f || (side && cell < 0) ||
		    !g_sky_have[side ? SKY_MOON : SKY_SUN])
			continue;
		/* a low arc to the south, seen without looking straight up */
		at[0] = g_pos[0] + cosf(a) * d;
		at[1] = g_pos[1] + g_up * up * 0.6f * d;
		at[2] = g_pos[2] - 0.8f * d;
		tint(NO_TINT);
		if (side) {
			sky_sprite(at, d * 0.06f, &g_sky_tex[SKY_MOON],
				   (cell % 4) * 0.25f, (cell / 4) * 0.25f,
				   0.25f, view);
			continue;
		}
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA,
			       GPU_ONE, GPU_SRC_ALPHA, GPU_ONE);
		sky_sprite(at, d * 0.18f, &g_sky_tex[SKY_SUN], 0.0f, 0.0f, 1.0f,
			   view);
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA,
			       GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA,
			       GPU_ONE_MINUS_SRC_ALPHA);
	}
	/* the clouds move CLOUD_SPEED units a second, the high ones half */
	seconds = osGetTime() / 1000.0;
	tint(g_light.world);
	if (g_sky_have[SKY_HIGH])
		cloud_layer(view, &g_sky_tex[SKY_HIGH], g_far * 0.85f,
			    g_far * 0.25f, 1.0f,
			    (float)fmod(seconds * CLOUD_SPEED * 0.5 /
						(g_far * 0.85),
					1.0));
	if (g_sky_have[SKY_CLOUDS])
		cloud_layer(view, &g_sky_tex[SKY_CLOUDS], g_far * 0.85f,
			    g_far * 0.12f, 1.5f,
			    (float)fmod(seconds * CLOUD_SPEED * 1.5 /
						(g_far * 0.85),
					1.0));
}

/*
 * Weather's particles (tools/weather3ds.py's zones/<zone>.wx): the zone's
 * generators for each weather, which make its rain, snow, dust, mist,
 * lightning and auroras while the weather is theirs, and for its water
 * (WX_ZONE: rivers, ponds, waterfalls, whatever the weather), whose
 * meshes last as long as the zone (a life of 0) while near. A generator makes
 * its particles, then waits; each starts at a random place about a
 * point, moves by its velocity and acceleration a tick (60 a second)
 * and is drawn till its life is out. The point is by the camera, in the
 * world's axes (rain) or ahead of it as it faces (WX_CAMERA: snow), or a
 * place in the zone (WX_IN_ZONE: mist about a jungle's trees), whose
 * generator makes nothing while the camera is out of its reach.
 *
 * Most particles are quads facing the camera: they may show their
 * quad's frames in turn, grow and lie flat (a ripple). Lightning and
 * auroras are meshes, turned and sized as their generators say, their
 * textures moving across them; one in the sky (WX_SKY) is drawn nearer,
 * and smaller as much, to fall short of the world's edge. Each fades in
 * and out by its curves (over its life, or by the time of day, as are
 * its colours) and with its distance, and may be lit by the zone's
 * light; its light is added, blended or darkens what is behind.
 *
 * The game keeps about a thousand drops in a storm. WX_MOST are kept
 * here, in a pool of their own: each generator makes its share of them,
 * and fewer while the frame is short of time (g_scale). The quads are
 * written each frame into one of two buffers in linear memory, the other
 * being drawn, a draw for each texture, blend and light; a mesh is kept
 * in linear memory once and drawn for each of its particles. The file is
 * read at zone-in: its generators, curves and meshes' places are kept
 * on the heap, the rest let go once on the GPU.
 *
 * The zone's lamps, torches and fires (tools/glows3ds.py's
 * zones/<zone>.glow) are generators too, in a set of their own, so that
 * a storm never takes a lamp's drops. Hundreds of lamps share a few
 * looks: a generator is kept once, with a spot for each place it stands
 * at. Only those near enough run, the nearest first, as far as the
 * set's budgets of quads and of meshes go (wx_near).
 */
#define WX_TEXTURES 8
#define WX_GROUPS 8
#define WX_MOST 320
#define WX_MESHES 96 /* mesh particles drawn a frame */
#define WX_TICKS 60.0f
#define WX_UNIT 256.0f /* quad positions' steps a unit, in 16 bits */
#define WX_QUAD 64 /* bytes: 4 vertices */
#define WX_IN_ZONE 0 /* a generator's frame: a place in the zone */
#define WX_CAMERA 2 /* the camera's axes */
#define WX_KEYS 8
#define WX_NONE 255 /* no mesh, no curve */
#define WX_UNTEXTURED 0xFFFF /* a mesh piece's texture: none */
#define WX_ZONE "~zon" /* the folder of the zone's own, always made */
#define WX_SKY_NEAR 0.8f /* a sky mesh's farthest, a share of the reach */
#define GLOW_MOST 256 /* lamps' drops */
#define GLOW_QUADS 160.0f /* of them, at full speed */
#define GLOW_MESHES 48.0f
#define GLOW_REACH 100.0f /* the farthest a lamp is drawn */
#define GLOW_RINGS 20
#define GLOW_PULL 0.99f /* nearer than the glass a lamp's light lies on */
#define GLOW_EDGE 5.0f /* units a lamp fades over at the budget's edge */
/* how a generator's drops are turned */
enum { WX_FIXED, WX_UPRIGHT, WX_FACING };
enum { WX_ZYX, WX_XYZ, WX_ZXY }; /* the order of the turns */
enum { WX_ADD, WX_BLEND, WX_DARKEN };
enum { WX_ALPHA, WX_FADES, WX_RED, WX_GREEN, WX_BLUE, WX_CURVES };
struct wx_curve {
	u32 n;
	float keys[WX_KEYS][2];
};
struct wx_gen {
	char folder[4];
	u8 tex, mesh, nmesh, frame, sky, blend, lit, pick, flat;
	u8 curve[WX_CURVES], group, pad;
	u16 count, wait, rnd, life;
	float quad[8], at[3], vel[3], acc[3], ball[2], stretch[3], size[3];
	float grow[3];
	u8 colour[4];
	u16 frames, cols;
	float cell[2], fade[2], damp, turn[3], spin[3], rate[3], scroll[2];
	/* a .wx's generator ends here, a .glow's has these too */
	u8 face, order, none[2];
	float size_more[3], size_all, grow_more[3], rate_more[3], each[3];
	float grow_gain[3], rate_gain[3], out, pull, near_fade[2], roll[2];
	float deep[3], deep_from, deep_by;
	/* made here: a mesh's reach, a drop's, and whether it is lit now */
	float radius, reach;
	int dark;
};
_Static_assert(offsetof(struct wx_gen, face) == 212, "a .wx generator");
_Static_assert(offsetof(struct wx_gen, radius) == 336, "a .glow generator");
/* a mesh's piece: its place in the set's mesh, then as pack_batch has it */
struct wx_piece {
	u16 tex, verts, indices, pad;
	float org[3], scale, uvs[2], uvo[2];
};
_Static_assert(sizeof(struct wx_piece) == 40, "a .wx mesh piece");
/* a place a generator stands at */
struct wx_spot {
	float at[3];
	u16 gen, made; /* how many it made */
	float wait, owed;
	u8 making, kept, none[2]; /* kept: its lasting drop is made */
};
struct wx_drop {
	float at[3], vel[3], age;
	u16 spot, nth;
	u8 live, cell, seed;
};
struct wx_set {
	const char *magic, *path;
	size_t head, record; /* the file's header and generator, in bytes */
	u32 most; /* drops, and quads in a buffer */
	int lamps;
	/* one block: gen, then the others to drop */
	struct wx_gen *gen;
	struct wx_curve *curve;
	struct wx_piece *piece;
	u32 *piece_at; /* each piece's place in mesh */
	struct wx_spot *spot;
	struct wx_drop *drop;
	u32 ngens, nspots, ntex, ngroups, ncurves, npieces, next;
	C3D_Tex tex[WX_TEXTURES];
	/* each draw's texture, blend and light */
	struct wx_group {
		u8 tex, blend, lit;
	} group[WX_GROUPS];
	/* two buffers of quads, then the indices both use */
	u8 *geo, *mesh;
	u32 side, quads[WX_GROUPS];
	float cut[2]; /* how far quads and meshes run (lamps) */
};
static struct wx_set g_weather = {
	.magic = "XW3W0005",
	.path = "zones/%d.wx",
	.head = 16,
	.record = offsetof(struct wx_gen, face),
	.most = WX_MOST,
};
static struct wx_set g_glows = {
	.magic = "XG3L0001",
	.path = "zones/%d.glow",
	.head = 24,
	.record = offsetof(struct wx_gen, radius),
	.most = GLOW_MOST,
	.lamps = 1,
};
/* the zone whose lamps are to be shown, and whether they were read */
static int g_glow_zone = -1, g_glows_read;

static void wx_free(struct wx_set *w)
{
	for (u32 i = 0; i < w->ntex; ++i)
		C3D_TexDelete(&w->tex[i]);
	linearFree(w->geo);
	linearFree(w->mesh);
	free(w->gen);
	w->geo = w->mesh = NULL;
	w->gen = NULL;
	w->ngens = w->nspots = w->ntex = w->ngroups = 0;
	w->ncurves = w->npieces = w->next = 0;
	w->cut[0] = w->cut[1] = 0.0f;
	memset(w->quads, 0, sizeof(w->quads));
}

/* g's draw: one of the groups, or a new one; 0 when there is no room */
static int wx_group(struct wx_set *w, struct wx_gen *g)
{
	u32 i;

	for (i = 0; i < w->ngroups; ++i)
		if (w->group[i].tex == g->tex &&
		    w->group[i].blend == g->blend &&
		    w->group[i].lit == g->lit)
			break;
	if (i == WX_GROUPS)
		return 0;
	if (i == w->ngroups) {
		w->group[i].tex = g->tex;
		w->group[i].blend = g->blend;
		w->group[i].lit = g->lit;
		++w->ngroups;
	}
	g->group = (u8)i;
	return 1;
}

static u32 wx_textures(struct wx_set *w, const u8 *f, size_t size, size_t *at,
		       u32 n)
{
	for (u32 i = 0; i < n && *at + 16 <= size; ++i) {
		u32 t[4];
		C3D_Tex *tex = &w->tex[w->ntex];

		memcpy(t, f + *at, 16);
		*at += 16;
		if (*at + t[3] > size)
			return 0;
		if (i < WX_TEXTURES &&
		    C3D_TexInit(tex, t[1], t[2],
				t[0] ? GPU_RGBA4 : GPU_RGB565)) {
			memcpy(tex->data, f + *at,
			       t[3] < tex->size ? t[3] : tex->size);
			C3D_TexFlush(tex);
			C3D_TexSetFilter(tex, GPU_LINEAR, GPU_LINEAR);
			++w->ntex;
		}
		*at += t[3];
	}
	return 1;
}

/* a piece's vertices and indices in bytes, as the file has them */
static size_t wx_piece_bytes(const struct wx_piece *p)
{
	return 16u * p->verts + ((2u * p->indices + 3u) & ~3u);
}

/* the meshes' pieces: their places on the heap, their data in linear */
static int wx_meshes(struct wx_set *w, const u8 *f, size_t size, size_t *at)
{
	size_t start = *at, total = 0;

	for (u32 i = 0; i < w->npieces; ++i) {
		struct wx_piece *p = &w->piece[i];

		if (*at + sizeof(*p) > size)
			return 0;
		memcpy(p, f + *at, sizeof(*p));
		*at += sizeof(*p);
		w->piece_at[i] = (u32)total;
		total += wx_piece_bytes(p);
		*at += wx_piece_bytes(p);
		if (*at > size ||
		    (p->tex >= w->ntex && p->tex != WX_UNTEXTURED))
			return 0;
	}
	if (!total)
		return 1;
	w->mesh = linearAlloc(total);
	if (!w->mesh)
		return 0;
	*at = start;
	for (u32 i = 0; i < w->npieces; ++i) {
		*at += sizeof(struct wx_piece);
		memcpy(w->mesh + w->piece_at[i], f + *at,
		       wx_piece_bytes(&w->piece[i]));
		*at += wx_piece_bytes(&w->piece[i]);
	}
	GSPGPU_FlushDataCache(w->mesh, total);
	return 1;
}

/* how far a mesh of generator g reaches from its middle, at size 1 */
static float wx_radius(const struct wx_set *w, const struct wx_gen *g)
{
	float r = 0.0f;

	for (u32 k = g->mesh; g->mesh != WX_NONE && k < (u32)g->mesh + g->nmesh;
	     ++k) {
		const struct wx_piece *pc = &w->piece[k];

		r = fmaxf(r, sqrtf(pc->org[0] * pc->org[0] +
				   pc->org[1] * pc->org[1] +
				   pc->org[2] * pc->org[2]) +
				     1.8f * 32767.0f * pc->scale);
	}
	return r;
}

/* readies a generator as read; one the file has wrong makes nothing */
static void wx_ready(struct wx_set *w, struct wx_gen *g)
{
	int quad = g->mesh == WX_NONE, ok;

	g->frames = g->frames ? g->frames : 1;
	g->cols = g->cols ? g->cols : 1;
	if (!w->lamps) {
		g->face = quad && !g->flat ? WX_FACING : WX_FIXED;
		g->order = WX_ZXY;
		/* a .wx's quad turns about its middle alone */
		if (quad) {
			memset(g->turn, 0, 2 * sizeof(float));
			memset(g->spin, 0, sizeof(g->spin));
			memset(g->rate, 0, sizeof(g->rate));
		}
	}
	/* only a mesh lasts as long as the zone in a .wx */
	ok = (g->life || !quad || w->lamps) &&
	     (quad ? g->tex < w->ntex && wx_group(w, g) :
		     g->mesh + g->nmesh <= w->npieces);
	for (int c = 0; c < WX_CURVES; ++c)
		ok = ok &&
		     (g->curve[c] == WX_NONE || g->curve[c] < w->ncurves);
	if (!ok) {
		g->count = 0;
		g->life = 1;
		g->mesh = WX_NONE;
	}
	g->radius = wx_radius(w, g);
	g->reach = (g->ball[0] + g->ball[1]) *
			   fmaxf(g->stretch[0],
				 fmaxf(g->stretch[1], g->stretch[2])) +
		   g->radius *
			   fmaxf(g->size[0], fmaxf(g->size[1], g->size[2]));
}

/* the set's block on the heap for the counts n the file starts with */
static int wx_room(struct wx_set *w, const u16 *n)
{
	u32 spots = w->lamps ? n[4] : n[3];

	w->gen = calloc(1, n[3] * sizeof(*w->gen) + n[1] * sizeof(*w->curve) +
				   n[2] * (sizeof(*w->piece) + sizeof(u32)) +
				   spots * sizeof(*w->spot) +
				   w->most * sizeof(*w->drop));
	if (!w->gen)
		return 0;
	w->ncurves = n[1];
	w->npieces = n[2];
	w->ngens = n[3];
	w->nspots = spots;
	w->curve = (struct wx_curve *)(w->gen + n[3]);
	w->piece = (struct wx_piece *)(w->curve + n[1]);
	w->piece_at = (u32 *)(w->piece + n[2]);
	w->spot = (struct wx_spot *)(w->piece_at + n[2]);
	w->drop = (struct wx_drop *)(w->spot + spots);
	return 1;
}

/* where the generators stand: in a .wx, each at its own place */
static int wx_spots(struct wx_set *w, const u8 *f, size_t size, size_t at)
{
	if (w->lamps && at + 16 * w->nspots > size)
		return 0;
	for (u32 i = 0; i < w->nspots; ++i) {
		struct wx_spot *p = &w->spot[i];

		if (w->lamps) {
			memcpy(p, f + at + 16 * i, 14);
		} else {
			memcpy(p->at, w->gen[i].at, sizeof(p->at));
			p->gen = (u16)i;
		}
		if (p->gen >= w->ngens)
			return 0;
	}
	return 1;
}

/* the buffers for the set's quads, and the indices into them */
static int wx_buffers(struct wx_set *w)
{
	u16 *index;

	w->geo = linearAlloc(w->most * (2 * WX_QUAD + 6 * sizeof(u16)));
	if (!w->geo)
		return 0;
	index = (u16 *)(w->geo + 2 * w->most * WX_QUAD);
	for (u32 q = 0; q < w->most; ++q) {
		static const u16 corner[6] = { 0, 1, 2, 0, 2, 3 };

		for (int k = 0; k < 6; ++k)
			index[6 * q + k] = (u16)(4 * q + corner[k]);
	}
	GSPGPU_FlushDataCache(index, 6 * w->most * sizeof(u16));
	return 1;
}

static int wx_load(struct wx_set *w, int zone)
{
	char path[64], name[24];
	size_t size = 0, at = w->head;
	u16 n[8] = { 0 };
	u8 *f;

	wx_free(w);
	snprintf(name, sizeof(name), w->path, zone);
	data_path(path, sizeof(path), "%s", name);
	f = read_all(path, &size, 0);
	if (!f || size < w->head || memcmp(f, w->magic, 8))
		goto fail;
	memcpy(n, f + 8, w->head - 8);
	if (!n[3] || !wx_room(w, n) || !wx_textures(w, f, size, &at, n[0]) ||
	    at + n[1] * sizeof(struct wx_curve) > size)
		goto fail;
	memcpy(w->curve, f + at, n[1] * sizeof(struct wx_curve));
	at += n[1] * sizeof(struct wx_curve);
	if (!wx_meshes(w, f, size, &at) || at + n[3] * w->record > size)
		goto fail;
	for (u32 i = 0; i < n[3]; ++i) {
		memcpy(&w->gen[i], f + at, w->record);
		at += w->record;
		wx_ready(w, &w->gen[i]);
	}
	if (!wx_spots(w, f, size, at) || !wx_buffers(w))
		goto fail;
	free(f);
	return 1;
fail:
	free(f);
	wx_free(w);
	return 0;
}

/* reads the lamps of the zone we are in, or lets them go when off */
static void load_glows(void)
{
	u32 linear = linearSpaceFree(), heap = heap_free_kb();

	g_glows_read = g_lamp_glows;
	if (!g_lamp_glows) {
		wx_free(&g_glows);
		return;
	}
	if (wx_load(&g_glows, g_glow_zone))
		log_line(
			"zone %d: %lu lamps of %lu looks, %ld KB heap, %ld KB linear\n",
			g_glow_zone, g_glows.nspots, g_glows.ngens,
			(long)heap - (long)heap_free_kb(),
			((long)linear - (long)linearSpaceFree()) / 1024);
}

static float wx_rand(void)
{
	return (float)rand() / (float)RAND_MAX;
}

/* about how many of generator g live at once, as the game makes them */
static float wx_alive(const struct wx_gen *g)
{
	return g->life ? g->count * ceilf(g->life / (float)(g->wait + 1)) :
			 g->count;
}

/* v (x, z) from the camera's axes to the world's, as the camera faces */
static void wx_turn(float *v)
{
	float x = v[0], z = v[2];

	v[0] = x * cosf(g_yaw) + z * sinf(g_yaw);
	v[2] = z * cosf(g_yaw) - x * sinf(g_yaw);
}

/* curve c's value at t, from 0 to 1 */
static float wx_curve(const struct wx_set *w, u8 c, float t)
{
	const float (*k)[2] = w->curve[c].keys;
	u32 n = w->curve[c].n < WX_KEYS ? w->curve[c].n : WX_KEYS, i = 1;

	while (i < n - 1 && k[i][0] < t)
		++i;
	if (n < 2 || t <= k[0][0])
		return k[0][1];
	if (t >= k[i][0])
		return k[i][1];
	return k[i - 1][1] + (k[i][1] - k[i - 1][1]) * (t - k[i - 1][0]) /
				     (k[i][0] - k[i - 1][0]);
}

/* how far spot p is from the camera */
static float wx_away(const struct wx_spot *p)
{
	float d = 0.0f;

	for (int c = 0; c < 3; ++c) {
		float e = (c == 1 ? -g_up * p->at[c] : p->at[c]) - g_pos[c];

		d += e * e;
	}
	return sqrtf(d);
}

/*
 * Whether spot p of the weather makes its particles now: its weather's
 * (or the zone's), and, in the zone, the camera within its reach (its
 * fade's, or the world's drawn) and the farthest its particles start or
 * its mesh reaches from it
 */
static int wx_making(const struct wx_set *w, const struct wx_spot *p,
		     const char *now)
{
	const struct wx_gen *g = &w->gen[p->gen];

	if (memcmp(g->folder, now, 4) && memcmp(g->folder, WX_ZONE, 4))
		return 0;
	if (g->frame != WX_IN_ZONE)
		return 1;
	return wx_away(p) <
	       (g->fade[1] > 0.0f ? g->fade[1] : world_reach()) + g->reach;
}

/* the farthest whole ring of n whose drops all fit in the budget */
static float wx_cut(const float *n, float budget)
{
	u32 i;

	for (i = 0; i < GLOW_RINGS && (budget -= n[i]) >= 0.0f; ++i)
		;
	return (float)(i ? i : 1) * (GLOW_REACH / GLOW_RINGS);
}

/*
 * The lamps that run now: lit at this hour, and as near as the budgets
 * of quads and meshes reach, which shrink while the frame is short of
 * time. The edge moves slowly, as lamps come and go at it.
 */
static void wx_near(struct wx_set *w, float dt)
{
	float ring[2][GLOW_RINGS] = { 0 }, day = vana_hour() / 24.0f;
	float most = fminf(world_reach(), GLOW_REACH);
	const float budget[2] = { GLOW_QUADS, GLOW_MESHES };

	for (u32 k = 0; k < w->ngens; ++k) {
		struct wx_gen *g = &w->gen[k];

		g->dark = g->curve[WX_FADES] != WX_NONE &&
			  wx_curve(w, g->curve[WX_FADES], day) <= 0.0f;
	}
	for (u32 k = 0; k < w->nspots; ++k) {
		struct wx_spot *p = &w->spot[k];
		const struct wx_gen *g = &w->gen[p->gen];
		int mesh = g->mesh != WX_NONE;
		float d;

		p->making = 0;
		if (g->dark)
			continue;
		d = wx_away(p);
		if (d >= most || (g->fade[1] > 0.0f &&
				  d >= g->fade[1] + g->reach))
			continue;
		p->making = d < w->cut[mesh];
		ring[mesh][(u32)(d * GLOW_RINGS / GLOW_REACH)] += wx_alive(g);
	}
	for (int m = 0; m < 2; ++m) {
		float to = wx_cut(ring[m], budget[m] * g_scale);

		w->cut[m] = w->cut[m] > 0.0f ?
				    w->cut[m] + (to - w->cut[m]) *
							fminf(1.0f, 2.0f * dt) :
				    to;
	}
}

/* one of spot k's drops, or none when the pool is full: 1 if made */
static int wx_drop(struct wx_set *w, u32 k)
{
	struct wx_spot *spot = &w->spot[k];
	const struct wx_gen *g = &w->gen[spot->gen];
	/* the game's y is down: here it is down along -g_up */
	float down = -g_up;
	float r = wx_rand() * g->ball[0] + g->ball[1];
	float a = wx_rand() * 3.14159265f, b = wx_rand() * 3.14159265f;
	float d[3] = { r * cosf(b) * g->stretch[0],
		       -r * sinf(b) * sinf(a) * g->stretch[1],
		       r * sinf(b) * cosf(a) * g->stretch[2] };
	float vel[3] = { g->vel[0], g->vel[1], g->vel[2] };
	float from[3] = { 0.0f, 0.0f, 0.0f };
	float far = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);

	for (int c = 0; c < 3; ++c) {
		if (far > 0.0f)
			vel[c] += g->out * d[c] / far;
		d[c] += spot->at[c];
	}
	if (g->frame == WX_CAMERA) {
		wx_turn(d);
		wx_turn(vel);
	}
	if (g->frame != WX_IN_ZONE)
		memcpy(from, g_pos, sizeof(from));
	for (u32 n = 0; n < w->most; ++n) {
		struct wx_drop *p = &w->drop[(w->next + n) % w->most];

		if (p->live)
			continue;
		w->next = (w->next + n + 1) % w->most;
		p->at[0] = from[0] + d[0];
		p->at[1] = from[1] + d[1] * down;
		p->at[2] = from[2] + d[2];
		p->vel[0] = vel[0];
		p->vel[1] = vel[1] * down;
		p->vel[2] = vel[2];
		p->age = 0.0f;
		p->spot = (u16)k;
		p->nth = spot->made++;
		p->cell = (u8)(g->pick ? rand() % g->frames : 0);
		p->seed = (u8)rand();
		p->live = 1;
		return 1;
	}
	return 0;
}

/* the drops spot k makes in ticks, a share of its count */
static void wx_make(struct wx_set *w, u32 k, float ticks, float share)
{
	struct wx_spot *p = &w->spot[k];
	const struct wx_gen *g = &w->gen[p->gen];

	/* one that lasts as long as the zone: made once */
	if (!g->life) {
		if (!p->kept)
			p->kept = (u8)wx_drop(w, k);
		return;
	}
	p->wait -= ticks;
	while (p->wait <= 0.0f) {
		p->owed += g->count * share;
		for (; p->owed >= 1.0f; p->owed -= 1.0f)
			wx_drop(w, k);
		p->wait += g->wait + 1 + rand() % (g->rnd + 1);
	}
}

/* of the weather's drops, made with 3D on: each is drawn twice */
#define WX_3D_SHARE 0.5f

/* the set's generators make their drops; all drops move */
static void wx_step(struct wx_set *w, float dt)
{
	const char *now = weather_folder();
	float ticks = dt * WX_TICKS, alive = 0.0f, share = 1.0f, down = -g_up;

	if (w->lamps) {
		wx_near(w, dt);
	} else {
		for (u32 k = 0; k < w->nspots; ++k) {
			struct wx_spot *p = &w->spot[k];
			const struct wx_gen *g = &w->gen[p->gen];

			p->making = (u8)wx_making(w, p, now);
			/* meshes are few, and not in the quads' buffers */
			if (p->making && g->mesh == WX_NONE)
				alive += wx_alive(g);
		}
		share = alive > 0.0f ? fminf(1.0f, w->most / alive) * g_scale :
				       0.0f;
		if (g_3d_on)
			share *= WX_3D_SHARE;
	}
	for (u32 k = 0; k < w->nspots; ++k)
		if (w->spot[k].making)
			wx_make(w, k, ticks,
				w->gen[w->spot[k].gen].mesh == WX_NONE ? share :
									 1.0f);
	for (u32 i = 0; i < w->most; ++i) {
		struct wx_drop *p = &w->drop[i];
		struct wx_spot *spot = &w->spot[p->spot];
		const struct wx_gen *g = &w->gen[spot->gen];
		float damp;

		if (!p->live)
			continue;
		p->age += ticks;
		if (g->life ? p->age >= g->life : !spot->making) {
			p->live = 0;
			spot->kept = 0;
			continue;
		}
		damp = g->damp != 1.0f ? powf(g->damp, ticks) : 1.0f;
		for (int c = 0; c < 3; ++c) {
			p->at[c] += p->vel[c] * ticks;
			p->vel[c] += g->acc[c] * ticks * (c == 1 ? down : 1.0f);
			p->vel[c] *= damp;
		}
	}
}

static u8 wx_byte(float v)
{
	return (u8)fmaxf(0.0f, fminf(255.0f, v));
}

/*
 * drop p's colour (0x80 whole), d from the camera: its alpha by its
 * curve over its life, times its curve by the time of day and its fade
 * with distance; its red, green and blue by their curves
 */
static void wx_colour(const struct wx_set *w, const struct wx_drop *p, float d,
		      u8 *rgba)
{
	const struct wx_gen *g = &w->gen[w->spot[p->spot].gen];
	float life = g->life ? p->age / g->life : 0.0f;
	float day = vana_hour() / 24.0f;
	float alpha = g->curve[WX_ALPHA] != WX_NONE ?
			      wx_curve(w, g->curve[WX_ALPHA], life) * 255.0f :
			      g->colour[3];

	memcpy(rgba, g->colour, 4);
	for (int c = 0; c < 3; ++c)
		if (g->curve[WX_RED + c] != WX_NONE)
			rgba[c] = wx_byte(wx_curve(w, g->curve[WX_RED + c],
						   day) *
					  255.0f);
	if (g->curve[WX_FADES] != WX_NONE)
		alpha *= wx_curve(w, g->curve[WX_FADES], day);
	if (g->fade[1] > g->fade[0] && d > g->fade[0])
		alpha *= fmaxf(0.0f,
			       (g->fade[1] - d) / (g->fade[1] - g->fade[0]));
	if (d < g->near_fade[1])
		alpha *= fmaxf(0.0f, (d - g->near_fade[0]) /
					     (g->near_fade[1] -
					      g->near_fade[0] + 0.001f));
	if (w->lamps)
		alpha *= fmaxf(0.0f,
			       fminf(1.0f, (w->cut[g->mesh != WX_NONE] - d) /
						   GLOW_EDGE));
	rgba[3] = wx_byte(alpha);
}

static s16 wx_s16(float v)
{
	return (s16)fmaxf(-32767.0f, fminf(32767.0f, v * WX_UNIT));
}

/* where a drop is in the view, and its axes there, as long as its size */
struct wx_axes {
	C3D_FVec at, axis[3];
	float d, big; /* its distance, and its greatest size */
};

/* one of drop p's own random numbers, from 0 to 1 */
static float wx_own(const struct wx_drop *p, int i)
{
	return (float)((p->seed * (i * 2 + 3)) & 0xFF) / 255.0f;
}

/* column c of a matrix */
static C3D_FVec wx_column(const C3D_Mtx *m, int c)
{
	return FVec4_New(m->r[0].c[3 - c], m->r[1].c[3 - c], m->r[2].c[3 - c],
			 0.0f);
}

/* turns axes a and b about the third */
static void wx_spin(C3D_FVec *a, C3D_FVec *b, float turn)
{
	float c, s;
	C3D_FVec was = *a;

	if (turn == 0.0f)
		return;
	c = cosf(turn);
	s = sinf(turn);
	*a = FVec4_Add(FVec4_Scale(was, c), FVec4_Scale(*b, s));
	*b = FVec4_Subtract(FVec4_Scale(*b, c), FVec4_Scale(was, s));
}

/* a drop's turn and size, z deep in the view */
static void wx_shape(const struct wx_gen *g, const struct wx_drop *p, float z,
		     float *turn, float *size)
{
	float age = p->age, gain = 0.5f * age * age;

	for (int c = 0; c < 3; ++c) {
		float rate = g->rate[c] +
			     g->rate_more[c] * (2.0f * wx_own(p, 3 + c) - 1.0f);
		float grow = g->grow[c] +
			     g->grow_more[c] * (2.0f * wx_own(p, 9 + c) - 1.0f);

		turn[c] = g->turn[c] +
			  g->spin[c] * (2.0f * wx_own(p, c) - 1.0f) +
			  g->each[c] * p->nth + rate * age +
			  g->rate_gain[c] * gain;
		size[c] = g->size[c] + g->size_more[c] * wx_own(p, 6 + c) +
			  g->size_all * wx_own(p, 12) + grow * age +
			  g->grow_gain[c] * gain;
		if (g->deep[0] != 0.0f || g->deep_by != 0.0f)
			size[c] = g->deep[c] +
				  fmaxf(0.0f, z - g->deep_from) * g->deep_by;
	}
	if (g->roll[0] != 0.0f || g->roll[1] != 0.0f)
		turn[2] = z * g->roll[0] + g->roll[1];
}

/*
 * How much nearer the eye than it is a lamp's glow z deep is drawn, so
 * that its own lamp does not hide it. Its place and its size are times
 * this, which moves it on no pixel.
 */
static float wx_pull(const struct wx_gen *g, float z)
{
	float by = 1.0f - z / 32.0f;

	if (g->pull == 0.0f || z <= 0.5f || by <= 0.0f)
		return 1.0f;
	by = fmaxf(0.1f - 0.03f * g->pull * by * by, 0.05f);
	return fmaxf(0.1f / by, 0.5f / z);
}

/*
 * Where drop p is in the view and how it is turned and sized, the game's
 * y down along -g_up; in the sky, nearer and smaller as much
 */
static void wx_place(const struct wx_set *w, const struct wx_drop *p,
		     const C3D_Mtx *view, struct wx_axes *x)
{
	static const u8 order[][3] = { { 2, 1, 0 }, { 0, 1, 2 }, { 1, 0, 2 } };
	const struct wx_gen *g = &w->gen[w->spot[p->spot].gen];
	C3D_FVec *a = x->axis;
	float at[3], size[3], turn[3], k = 1.0f;

	x->d = 0.0f;
	for (int c = 0; c < 3; ++c) {
		at[c] = p->at[c] - g_pos[c];
		x->d += at[c] * at[c];
	}
	x->d = sqrtf(x->d);
	if (g->sky && x->d > WX_SKY_NEAR * world_reach())
		k = WX_SKY_NEAR * world_reach() / x->d;
	x->at = Mtx_MultiplyFVec4(view, FVec4_New(g_pos[0] + at[0] * k,
						  g_pos[1] + at[1] * k,
						  g_pos[2] + at[2] * k, 1.0f));
	wx_shape(g, p, x->at.z, turn, size);
	a[0] = FVec4_New(1.0f, 0.0f, 0.0f, 0.0f);
	a[1] = FVec4_New(0.0f, -1.0f, 0.0f, 0.0f);
	a[2] = FVec4_New(0.0f, 0.0f, -1.0f, 0.0f);
	if (g->flat) {
		/* y along the world's z */
		a[0] = wx_column(view, 0);
		a[1] = FVec4_Negate(wx_column(view, 2));
	} else if (g->face != WX_FACING) {
		a[1] = FVec4_Scale(wx_column(view, 1), -g_up);
		a[2] = FVec4_New(0.0f, 0.0f, 1.0f, 0.0f);
		if (g->face == WX_FIXED) {
			a[0] = wx_column(view, 0);
			a[2] = wx_column(view, 2);
		}
	}
	for (int i = 0; i < 3; ++i) {
		int c = order[g->order][i];

		wx_spin(&a[(c + 1) % 3], &a[(c + 2) % 3], turn[c]);
	}
	k *= wx_pull(g, x->at.z) * (w->lamps ? GLOW_PULL : 1.0f);
	if (!g->sky)
		x->at = FVec4_New(x->at.x * k, x->at.y * k, x->at.z * k, 1.0f);
	x->big = 0.0f;
	for (int c = 0; c < 3; ++c) {
		a[c] = FVec4_Scale(a[c], size[c] * k);
		x->big = fmaxf(x->big, fabsf(size[c] * k));
	}
}

/* drop p's quad, placed by x, written at q */
static void wx_quad(const struct wx_set *w, const struct wx_drop *p,
		    const struct wx_axes *x, u8 *q)
{
	const struct wx_gen *g = &w->gen[w->spot[p->spot].gen];
	float life = g->life ? p->age / g->life : 0.0f, cell[2];
	u32 at = g->pick ? p->cell : (u32)(life * g->frames);
	u8 colour[4];

	at = at < g->frames ? at : g->frames - 1u;
	cell[0] = (float)(at % g->cols) * g->cell[0];
	cell[1] = (float)(at / g->cols) * g->cell[1];
	wx_colour(w, p, x->d, colour);
	for (int k = 0; k < 4; ++k) {
		int hi_x = k == 1 || k == 2, hi_y = k >= 2;
		s16 *v = (s16 *)(q + 16 * k);
		C3D_FVec to = FVec4_Add(
			x->at,
			FVec4_Add(FVec4_Scale(x->axis[0],
					      g->quad[hi_x ? 4 : 0]),
				  FVec4_Scale(x->axis[1],
					      g->quad[hi_y ? 5 : 1])));

		v[0] = wx_s16(to.x);
		v[1] = wx_s16(to.y);
		v[2] = wx_s16(to.z);
		v[3] = 0;
		v[4] = (s16)(32767.0f * (g->quad[hi_x ? 6 : 2] + cell[0]));
		v[5] = (s16)(32767.0f * (g->quad[hi_y ? 7 : 3] + cell[1]));
		memcpy(q + 16 * k + 12, colour, 4);
	}
}

/* the live drops' quads of draw group t, written at q */
static u32 wx_quads(const struct wx_set *w, const C3D_Mtx *view, u32 t, u8 *q,
		    u32 room)
{
	u32 n = 0;

	for (u32 i = 0; i < w->most && n < room; ++i) {
		const struct wx_drop *p = &w->drop[i];
		const struct wx_gen *g = &w->gen[w->spot[p->spot].gen];
		struct wx_axes x;

		if (!p->live || g->mesh != WX_NONE || g->group != t)
			continue;
		wx_place(w, p, view, &x);
		/* behind the eye: not drawn */
		if (x.at.z < 0.5f)
			continue;
		wx_quad(w, p, &x, q + WX_QUAD * n);
		++n;
	}
	return n;
}

static void wx_blend(int blend)
{
	if (blend == WX_ADD)
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA,
			       GPU_ONE, GPU_SRC_ALPHA, GPU_ONE);
	else if (blend == WX_DARKEN)
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ZERO,
			       GPU_ONE_MINUS_SRC_ALPHA, GPU_ZERO,
			       GPU_ONE_MINUS_SRC_ALPHA);
	else
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA,
			       GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA,
			       GPU_ONE_MINUS_SRC_ALPHA);
}

/* the second stage: what is drawn times rgba (0x80 whole), twice over */
static void wx_stage(const u8 *rgba)
{
	C3D_TexEnv *e = C3D_GetTexEnv(1);

	C3D_TexEnvInit(e);
	C3D_TexEnvSrc(e, C3D_Both, GPU_PREVIOUS, GPU_CONSTANT, 0);
	C3D_TexEnvFunc(e, C3D_Both, GPU_MODULATE);
	C3D_TexEnvScale(e, C3D_Both, GPU_TEVSCALE_2);
	C3D_TexEnvColor(e, (u32)rgba[0] | (u32)rgba[1] << 8 |
				   (u32)rgba[2] << 16 | (u32)rgba[3] << 24);
}

/*
 * The zone's own sky, in sky_extras()'s place: 0 when it has none. A
 * weather the zone has no sky for shows the fine one, as sky_now() does.
 */
#define DOME_NEAR 0.9f /* its farthest corner, as a share of g_far */

static int sky_dome(const C3D_Mtx *view)
{
	static struct dome_draw draw[DOME_DRAWS];
	unsigned int c[SKY_COLOURS];
	float h[SKY_COLOURS];
	struct dome_view v = {
		.view = view,
		.up = g_up,
		.eye = { g_pos[0], g_pos[1], g_pos[2] },
		.far = g_far * DOME_NEAR,
		.hour = vana_hour(),
		.day = vana_now() / VANA_DAY_SECONDS,
		.seconds = osGetTime() / 1000.0,
		.dt = g_dt,
		.one_cloud = g_3d_on,
	};
	u32 n, tris = 0;

	if (!g_zone.vana_ms || !dome_have())
		return 0;
	v.weather = sky_at(v.hour, weather_folder(), c, h) ? weather_folder() :
							     "fine";
	n = dome_draws(&v, draw);
	for (u32 i = 0; i < n; ++i) {
		const struct dome_draw *d = &draw[i];

		wx_blend(d->blend);
		wx_stage(d->rgba);
		for (u32 k = 0; k < d->npieces; ++k) {
			const struct dome_piece *p = &d->piece[k];
			struct pack_batch b = {
				.flags = B_VALPHA | B_ALPHA2X,
				.verts = p->verts,
				.indices = p->indices,
				.voff = p->voff,
				.ioff = p->ioff,
				.org = { p->org[0], p->org[1], p->org[2] },
				.scale = p->scale,
				.uvs = { p->uvs[0], p->uvs[1] },
				.uvo = { p->uvo[0] + d->shift[0],
					 p->uvo[1] + d->shift[1] },
			};

			draw_with(&b, dome_geometry(), &d->mv, p->tex, &tris);
		}
	}
	tint(NO_TINT);
	return 1;
}

/*
 * The sky, before the zone, at the depth the screen is cleared to. Drawn
 * after the zone it fills less of the screen, but on a console it flickers
 * to white, and the blended ground can cover the characters. With 3D on it
 * also needs render()'s splits around it. Azahar shows none of this, and
 * the cause is not known.
 */
static void zone_sky(const C3D_Mtx *view)
{
	if (perf_test() == PERF_NO_SKY)
		return;
	fog(0);
	g_comb = -1;
	C3D_DepthMap(true, 0.0f, 0.0f);
	C3D_DepthTest(true, GPU_GEQUAL, GPU_WRITE_COLOR);
	if (!sky_dome(view))
		sky_extras(view);
	g_comb = -1;
}

/* the live drops' meshes, a draw for each piece */
static void wx_draw_meshes(struct wx_set *w, const C3D_Mtx *view,
			   u32 *tris)
{
	u32 drawn = 0;

	for (u32 i = 0; i < w->most && drawn < WX_MESHES; ++i) {
		const struct wx_drop *p = &w->drop[i];
		const struct wx_gen *g = &w->gen[w->spot[p->spot].gen];
		struct wx_axes x;
		u8 rgba[4];
		C3D_Mtx mv;

		if (!p->live || g->mesh == WX_NONE)
			continue;
		wx_place(w, p, view, &x);
		/* all of it behind the eye */
		if (x.at.z < -x.big * g->radius)
			continue;
		mv.r[0] = FVec4_New(x.axis[0].x, x.axis[1].x, x.axis[2].x,
				    x.at.x);
		mv.r[1] = FVec4_New(x.axis[0].y, x.axis[1].y, x.axis[2].y,
				    x.at.y);
		mv.r[2] = FVec4_New(x.axis[0].z, x.axis[1].z, x.axis[2].z,
				    x.at.z);
		mv.r[3] = FVec4_New(0.0f, 0.0f, 0.0f, 1.0f);
		wx_colour(w, p, x.d, rgba);
		if (!rgba[3] && g->blend != WX_DARKEN)
			continue;
		if (g->lit && g_lit)
			for (int c = 0; c < 3; ++c)
				rgba[c] = wx_byte(
					rgba[c] *
					(float)(g_light.world >> (16 - 8 * c) &
						0xFF) /
					128.0f);
		wx_blend(g->blend);
		wx_stage(rgba);
		if (g->sky)
			fog(0);
		for (u32 k = g->mesh; k < (u32)g->mesh + g->nmesh; ++k) {
			const struct wx_piece *pc = &w->piece[k];
			struct pack_batch b = {
				.flags = B_VALPHA | B_ALPHA2X,
				.verts = pc->verts,
				.indices = pc->indices,
				.voff = w->piece_at[k],
				.ioff = w->piece_at[k] + 16u * pc->verts,
				.org = { pc->org[0], pc->org[1], pc->org[2] },
				.scale = pc->scale,
				.uvs = { pc->uvs[0], pc->uvs[1] },
				.uvo = { pc->uvo[0] + g->scroll[0] * p->age,
					 pc->uvo[1] + g->scroll[1] * p->age },
			};

			draw_with(&b, w->mesh, &mv,
				  pc->tex == WX_UNTEXTURED ? NULL :
							     &w->tex[pc->tex],
				  tris);
		}
		if (g->sky)
			fog(1);
		++drawn;
	}
}

/*
 * The set's drops, moved and drawn: the meshes, then the quads, a draw
 * for each group. The second eye draws what the first wrote, as it moves
 * nothing on (g_dt 0).
 */
static void wx_draw(struct wx_set *w, const C3D_Mtx *view, u32 *tris)
{
	struct pack_batch b = {
		.flags = B_VALPHA | B_ALPHA2X | B_CLAMP,
		.scale = 1.0f / WX_UNIT,
		.uvs = { 1.0f / 32767.0f, 1.0f / 32767.0f },
	};
	C3D_Mtx eye;
	u32 at = 0;

	if (!w->geo)
		return;
	if (g_dt > 0.0f) {
		w->side = !w->side;
		wx_step(w, g_dt);
		for (u32 t = 0; t < w->ngroups; ++t) {
			u8 *q = w->geo + (w->side * w->most + at) * WX_QUAD;

			w->quads[t] = wx_quads(w, view, t, q, w->most - at);
			at += w->quads[t];
		}
		GSPGPU_FlushDataCache(w->geo + w->side * w->most * WX_QUAD,
				      at * WX_QUAD);
	}
	if (w->mesh)
		wx_draw_meshes(w, view, tris);
	Mtx_Identity(&eye);
	at = 0;
	for (u32 t = 0; t < w->ngroups; ++t) {
		const struct wx_group *grp = &w->group[t];

		if (!w->quads[t])
			continue;
		wx_blend(grp->blend);
		tint(grp->lit ? g_light.world : NO_TINT);
		b.verts = 4 * w->quads[t];
		b.indices = 6 * w->quads[t];
		b.voff = (w->side * w->most + at) * WX_QUAD;
		b.ioff = 2 * w->most * WX_QUAD;
		draw_with(&b, w->geo, &eye, &w->tex[grp->tex], tris);
		at += w->quads[t];
	}
	tint(NO_TINT);
	set_pass(1);
}

/* the zone's lamps, read or let go as the setting says */
static void draw_glows(const C3D_Mtx *view, u32 *tris)
{
	/* the first eye: nothing drawn yet this frame has them */
	if (g_dt > 0.0f && g_glow_zone >= 0 && g_glows_read != g_lamp_glows)
		load_glows();
	if (!g_zone.in_mog_house && !town_hidden())
		wx_draw(&g_glows, view, tris);
}

/*
 * A near cell drawn the frame before and not this one is a hole in the
 * ground for a frame: logged with why, at most once a second.
 */
#define NEAR_GONE 30.0f
static void near_gone(u32 i, float d, float draw, const C3D_Mtx *vp)
{
	static u64 last;
	u64 now = osGetTime();

	if (now - last < 1000)
		return;
	last = now;
	log_line("near cell %lu gone: d %.1f reach %.1f state %lu seen %d\n",
		 (unsigned long)i, d, draw, (unsigned long)state_of(&g_geo[i]),
		 visible(vp, &g_cells[i]));
}

/*
 * Which of a cell's batches are drawn: the solid ones, the cut-out ones
 * (plants, by the alpha test), or the blended ones
 */
enum cell_part { CELL_SOLID, CELL_CUT, CELL_BLENDED };

static void draw_cell(u32 i, enum cell_part part, const C3D_Mtx *view,
		      u32 *batches, u32 *tris)
{
	const struct pack_cell *c = &g_cells[i];
	u32 first = g_geo[i].far ? c->far_first : c->near_first;
	u32 count = g_geo[i].far ? c->far_count : c->near_count;

	for (u32 k = 0; k < count; ++k) {
		const struct pack_batch *b = &g_batches[first + k];
		int blend = (b->flags & B_BLEND) != 0;
		int cut = (b->flags & B_ATEST) != 0;

		if (blend != (part == CELL_BLENDED) ||
		    (part == CELL_SOLID && cut) || (part == CELL_CUT && !cut))
			continue;
		draw_batch(b, cell_base(i), view, tris);
		++*batches;
	}
}

static void render(C3D_RenderTarget *target, const C3D_Mtx *pproj,
		   const C3D_Mtx *pview, u32 *cells, u32 *batches, u32 *tris)
{
	C3D_Mtx proj = *pproj, view = *pview, vp;
	float lod = g_lod * g_scale, draw = world_reach();
	/*
	 * A cell drawn last frame stays a little past the reach, but not
	 * past the cap: cap_cells() waits for those cells to stop being drawn.
	 */
	float keep = fminf(draw * CELL_KEEP, g_cell_cap);
	float anchor[3];

	for (int k = 0; k < 3; ++k)
		anchor[k] = roundf(g_pos[k] / ANCHOR_STEP) * ANCHOR_STEP;
	Mtx_Multiply(&vp, &proj, &view);

	C3D_RenderTargetClear(target, C3D_CLEAR_ALL, CLEAR_COLOR, 0);
	C3D_FrameDrawOn(target);
	perf_viewport(target);
	g_comb = -1;
	sky(target);
	perf_split();
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_proj, &proj);
	C3D_CullFace(GPU_CULL_NONE);
	g_lit = g_zone.vana_ms && light_now(&g_light);
	/* the PC lights this scene by its glows, which the sky file lacks */
	if (g_lit && g_event_area == 541)
		g_light.world = 0x38344C;
	g_comb = -1;

	*cells = 0;
	*batches = 0;
	*tris = 0;
	zone_sky(&view);
	perf_split();
	for (int pass = 0; pass < 2; ++pass) {
		set_pass(pass);
		tint(g_light.world);
		fog(1);
		area_light();
		g_anchor = anchor;
		for (u32 i = 0; !town_hidden() && i < g_head->ncell; ++i) {
			const struct pack_cell *c = &g_cells[i];
			struct cell_geo *g = &g_geo[i];
			float d = g->d;
			int was = g->used + 1 >= g_frame;

			if (!pass)
				g->shown = 0;
			if (!pass && d > lod * CELL_KEEP)
				g->far = 1;
			else if (!pass && d < lod)
				g->far = 0;
			if (d > (was ? keep : draw) || state_of(g) != GEO_IN ||
			    !visible(&vp, c)) {
				if (!pass && was && d < NEAR_GONE)
					near_gone(i, d, draw, &vp);
				continue;
			}
			*cells += !pass;
			g->used = g_frame;
			g->shown = 1;
			draw_cell(i, pass ? CELL_BLENDED : CELL_SOLID, &view,
				  batches, tris);
		}
		/* after the rest, so that few draws change the alpha test */
		for (u32 i = 0; !pass && !town_hidden() && i < g_head->ncell;
		     ++i)
			if (g_geo[i].shown)
				draw_cell(i, CELL_CUT, &view, batches, tris);
		g_anchor = NULL;
		if (!g_zone.in_mog_house)
			draw_doors(&view, pass, tris);
		area_light_end();
		if (!pass && !g_zone.in_mog_house)
			draw_flocks(&view, tris);
		if (!pass && g_zone.in_mog_house)
			draw_furniture(&view, tris);
		if (!pass && !g_zone.in_mog_house)
			draw_ships(&view, tris);
		if (pass) {
			/* effects make their own light */
			tint(NO_TINT);
			draw_dust(&view, tris);
			draw_effects(&view, tris);
			draw_world_fx(&view, tris);
			draw_scene_fx(&view, tris, 0);
			draw_scene_fx(&view, tris, 1);
			draw_rfx(&view, tris);
			perf_split();
			if (perf_test() != PERF_NO_WEATHER)
				wx_draw(&g_weather, &view, tris);
			draw_glows(&view, tris);
		}
		/*
		 * The characters, after the zone's opaque pass. citro3d keeps
		 * each split part until C3D_FrameEnd, so the GPU starts on the
		 * frame only when it ends.
		 */
		if (pass)
			continue;
		perf_split();
		g_cdraws = 0;
		g_ctris = 0;
		if (g_chars_on) {
			u64 t = svcGetSystemTick();

			draw_shadows(&proj, &view, tris);
			tint(g_light.people);
			chars_draw(&proj, &view, &g_cdraws, &g_ctris);
			anim_draw(&proj, &view, &g_cdraws, &g_ctris);
			people_light();
			gear_draw(&proj, &view, &g_cdraws, &g_ctris);
			perf_add(PERF_CHARS, svcGetSystemTick() - t);
			perf_split();
			C3D_BindProgram(&g_prog);
			set_attributes();
			C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_proj, &proj);
			set_pass(0);
			standins(&view);
			g_comb = -1;
		}
	}
	tint(NO_TINT);
	fog(0);
}

/*
 * The map on the bottom screen (Y, the game's Map): the zone seen from
 * just above our character's head, so that roofs and ceilings are left
 * out, north up, and a marker for each character. It is
 * drawn every MAP_EVERY frames, from the far models. While it shows, the
 * text goes to a console of its own that no screen shows.
 */
#define MAP_HALF 24.0f /* half the map's height, in units */
#define MAP_ABOVE 4.0f /* how far above our feet it is seen from */
#define MAP_RANGE 50.0f /* the cells drawn on it, this near the camera */
#define MAP_EVERY 3
#define MAP_TRANSFER_FLAGS                                     \
	(GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | \
	 GX_TRANSFER_RAW_COPY(0) |                             \
	 GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |        \
	 GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565) |      \
	 GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))
/* the markers' colours, as the GPU's constant takes them: 0xAABBGGRR */
#define MAP_ME 0xFFFFFFFF
#define MAP_PLAYER 0xFFFFA040
#define MAP_NPC 0xFF40E040
#define MAP_MONSTER 0xFF3030F0
#define MAP_TARGET 0xFF00FFFF
#define MAP_CRYSTAL 0xFFFFE020

static C3D_RenderTarget *g_map_target;
static PrintConsole *g_text, g_hidden;
static int g_map;
static u8 *g_marker; /* a triangle pointing along x, as zone vertices */

/* a few vertices of one colour, at a place, turned and scaled */
static void shape(const C3D_Mtx *view, const u8 *vertices, int n,
		  const float at[3], float yaw, float size, u32 colour)
{
	C3D_BufInfo *buf = C3D_GetBufInfo();
	C3D_TexEnv *env = C3D_GetTexEnv(0);
	C3D_Mtx mv = *view;

	Mtx_Translate(&mv, at[0], at[1], at[2], true);
	Mtx_RotateY(&mv, yaw, true);
	Mtx_Scale(&mv, size, size, size);
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_view, &mv);
	C3D_FVUnifSet(GPU_VERTEX_SHADER, g_u_place, 0, 0, 0, 1);
	C3D_TexEnvInit(env);
	C3D_TexEnvSrc(env, C3D_Both, GPU_CONSTANT, 0, 0);
	C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
	C3D_TexEnvColor(env, colour);
	BufInfo_Init(buf);
	BufInfo_Add(buf, vertices, VERTEX, 4, 0x2130);
	C3D_DrawArrays(GPU_TRIANGLES, 0, n);
}

static void marker(const C3D_Mtx *view, const float at[3], float yaw,
		   float size, u32 colour)
{
	shape(view, g_marker, 3, at, yaw, size, colour);
}

/*
 * A home point's crystal is an effect, which is not drawn here: a
 * turning diamond stands in for it, by the NPC's name
 */
static int crystal(const struct xi_entity *e)
{
	return !strncmp(e->name, "Home Point", 10) ||
	       !strncmp(e->name, "HomePoint", 9);
}

static void standins(const C3D_Mtx *view)
{
	static u8 *diamond;
	/* its top and bottom, then the four round its middle */
	static const short tip[6][3] = {
		{ 0, 2, 0 }, { 0, -2, 0 }, { 1, 0, 0 },
		{ 0, 0, 1 }, { -1, 0, 0 }, { 0, 0, -1 },
	};
	float spin = (float)(osGetTime() % 4000) * 6.2831853f / 4000.0f;

	if (!diamond) {
		short (*v)[8] = linearAlloc(24 * 16);

		if (!v)
			return;
		memset(v, 0, 24 * 16);
		for (int k = 0; k < 8; ++k) {
			int side = k >> 1;
			int corner[3] = { k & 1, 2 + side, 2 + (side + 1) % 4 };

			for (int c = 0; c < 3; ++c)
				memcpy(v[3 * k + c], tip[corner[c]], 6);
		}
		GSPGPU_FlushDataCache(v, 24 * 16);
		diamond = (u8 *)v;
	}
	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		float at[3] = { e->pos[0], e->pos[1] + 1.6f * g_up, e->pos[2] };

		/* one recorded from the PC is drawn as that, not as this */
		if (e->seen && !e->hidden && crystal(e) &&
		    !(e->kind == XI_MODEL && world_fx(e->model)))
			shape(view, diamond, 24, at, spin, 0.4f, MAP_CRYSTAL);
	}
}

/*
 * Names over heads, as the game draws them: in its small italic letters
 * (font/font), spaced out, over everyone drawn, ours too. Players' are
 * white, NPCs' green, and monsters' pale yellow, red once we or our
 * party claim them, or magenta when someone else has. A name shrinks
 * with its distance, though not as fast as the body under it, and the
 * target has the cursor over it. Doors, signs and the like have none.
 *
 * A name is drawn in the world (tags.c), so the depth buffer hides it
 * behind walls and bodies. Its quad is sized from the pixels it should
 * have on screen. Names fade out over the last NAME_FADE of the draw
 * distance. The target's cursor is the HUD's (tag_cursors()), and shows
 * through walls.
 */
#define NAME_HEIGHT 2.2f /* above the feet, when its model is not posed */
#define NAME_FADE 0.25f
/* pixels a unit at a distance of one unit: 120 over tan(55 / 2 degrees) */
#define FOCAL 230.5f
#define TAG_PLAYER 0xECE8ECFFu
#define TAG_NPC 0xB0E8B0FFu
#define TAG_MONSTER 0xE8E8B0FFu
#define TAG_OURS 0xE87070FFu
#define TAG_THEIRS 0xE870E8FFu
/* a name's height in pixels at TAG_NEAR, and the least and most */
#define TAG_PX 9.0f
#define TAG_NEAR 6.0f
#define TAG_PX_LEAST 6.0f
#define TAG_PX_MOST 10.0f
#define TAG_LETTER 11.0f /* the letters' height in their texture */
/*
 * Config's Names: each group's names shown, shown only on the target, or
 * hidden (NAME_SHOWN...), and their size (0 small, 1 as the game's, 2
 * large)
 */
enum {
	NAMES_PLAYERS,
	NAMES_PARTY,
	NAMES_NPCS,
	NAMES_MONSTERS,
	NAMES_OURS,
	NAME_GROUPS
};
enum { NAME_SHOWN, NAME_TARGET, NAME_HIDDEN };
static const char *const name_label[NAME_GROUPS] = { "Players", "Party", "NPCs",
						     "Monsters", "Our own" };
static const char *const name_key[NAME_GROUPS] = { "players", "party", "npcs",
						   "monsters", "ours" };
static const float name_scale[3] = { 0.8f, 1.0f, 1.3f };
static int g_name_show[NAME_GROUPS], g_name_size = 1;

static void names_load(const char *key, int v)
{
	for (int k = 0; k < NAME_GROUPS; ++k)
		if (!strcmp(key, name_key[k]))
			g_name_show[k] = v < 0 ? 0 : v > 2 ? 2 : v;
}
#define TAGS 96
struct tag {
	float x, y, px, depth; /* on the screen, for the cursor */
	float head[3]; /* in view space */
	u32 rgba;
	u8 cursor;
	char name[24];
};
static struct tag g_tags[TAGS];
static int g_ntags;
static const char *npc_name(u32 id);
static int in_party(int i);

/* whether we or our party have claimed monster e */
static int claimed_by_us(const struct xi_entity *e)
{
	if (!e->claim)
		return 0;
	if (g_zone.login && e->claim == g_zone.login->character)
		return 1;
	for (int k = 0; k < g_zone.nmembers; ++k)
		if (g_zone.member[k].id == e->claim)
			return 1;
	return 0;
}

static u32 tag_colour(const struct xi_entity *e)
{
	if (e->is_player)
		return TAG_PLAYER;
	if (!e->monster)
		return TAG_NPC;
	return !e->claim	? TAG_MONSTER :
	       claimed_by_us(e) ? TAG_OURS :
				  TAG_THEIRS;
}

/*
 * With TAGS names already, the farthest's place (the target's kept) for
 * one nearer than it (depth), else NULL: a crowd's nearest names show
 */
static struct tag *farthest_tag(float depth)
{
	struct tag *far = NULL;

	for (int k = 0; k < g_ntags; ++k)
		if (!g_tags[k].cursor && g_tags[k].depth > depth &&
		    (!far || g_tags[k].depth > far->depth))
			far = &g_tags[k];
	return far;
}

/*
 * A battlefield's fence (0x075): a ring of dots on the ground at our
 * feet's height, put on the screen as names() puts names
 */
#define FENCE_DOTS 64
static float g_fence_dot[FENCE_DOTS][2];
static int g_nfence_dots;

static void fence_dots(const C3D_Mtx *vp)
{
	const struct xi_zone *z = &g_zone;
	float from = hypotf(g_me[0] - z->fence_x, g_me[2] - z->fence_z);

	g_nfence_dots = 0;
	if (z->fence_r <= 0 || (z->fence_far > 0 && from > z->fence_far))
		return;
	for (int k = 0; k < FENCE_DOTS; ++k) {
		float a = 2.0f * (float)M_PI * k / FENCE_DOTS;
		C3D_FVec p = Mtx_MultiplyFVec4(
			vp,
			FVec4_New(z->fence_x + z->fence_r * cosf(a), g_me[1],
				  z->fence_z + z->fence_r * sinf(a), 1.0f));

		if (p.w <= 0.1f || p.w > g_far)
			continue;
		g_fence_dot[g_nfence_dots][0] = (p.x / p.w + 1.0f) * 200.0f;
		g_fence_dot[g_nfence_dots][1] = (1.0f - p.y / p.w) * 120.0f;
		++g_nfence_dots;
	}
}

/* whether Config's Names show entity i's name */
static int name_shown(const struct xi_entity *e, int i)
{
	int group = i == g_zone.self_index ? NAMES_OURS :
		    in_party(i)		   ? NAMES_PARTY :
		    e->is_player	   ? NAMES_PLAYERS :
		    e->monster		   ? NAMES_MONSTERS :
					     NAMES_NPCS;

	return g_name_show[group] == NAME_SHOWN ||
	       (g_name_show[group] == NAME_TARGET && i == g_target);
}

static void names(const C3D_Mtx *view)
{
	C3D_Mtx proj, vp;

	Mtx_Persp(&proj, C3D_AngleFromDegrees(g_fov), C3D_AspectRatioTop, 0.5f,
		  g_far, true);
	Mtx_Multiply(&vp, &proj, view);
	fence_dots(&vp);
	g_ntags = 0;
	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		const float *at = i == g_zone.self_index ? g_me : e->pos;
		float dx = at[0] - g_pos[0], dz = at[2] - g_pos[2];
		C3D_FVec p;
		float x, y, top;
		struct tag *t;
		/*
		 * a player's name from the server, an NPC's from the zone's
		 * list, else the server's (a trust's, a pet's); doors and such
		 * have none, and show only the target's cursor
		 */
		const char *listed;
		const char *name;
		float far, fade;
		C3D_FVec h;

		if (!e->seen || e->hidden || g_event_area)
			continue;
		far = dx * dx + dz * dz;
		if (far > g_far * g_far)
			continue;
		listed = e->is_player ? NULL : npc_name(e->id);
		name = listed && listed[0] ? listed : e->name;
		if (event_name(e->id))
			name = event_name(e->id);
		if (!name || e->kind == XI_OTHER)
			name = "";
		if (!name_shown(e, i))
			name = "";
		if (!name[0] && i != g_target)
			continue;
		top = gear_top(e->id);
		/* no name over a character that is not drawn */
		if (name[0] && i != g_zone.self_index && i != g_target &&
		    (!top || sqrtf(far) > gear_cut()))
			continue;
		top = top ? top + 0.3f * (top > 0 ? 1.0f : -1.0f) :
			    NAME_HEIGHT * g_up;
		p = Mtx_MultiplyFVec4(&vp, FVec4_New(at[0], at[1] + top, at[2],
						     1.0f));
		if (p.w <= 0.1f)
			continue;
		x = (p.x / p.w + 1.0f) * 200.0f;
		y = (1.0f - p.y / p.w) * 120.0f;
		if (x < -50.0f || x > 450.0f || y < -20.0f || y > 260.0f)
			continue;
		h = Mtx_MultiplyFVec4(view, FVec4_New(at[0], at[1] + top, at[2],
						      1.0f));
		t = g_ntags < TAGS ? &g_tags[g_ntags++] : farthest_tag(p.w);
		if (!t)
			continue;
		t->x = x;
		t->y = y;
		t->depth = p.w;
		t->head[0] = h.x;
		t->head[1] = h.y;
		t->head[2] = h.z;
		t->px = name_scale[g_name_size] *
			fminf(TAG_PX_MOST,
			      fmaxf(TAG_PX_LEAST,
				    TAG_PX * powf(TAG_NEAR / p.w, 0.7f)));
		fade = (g_far - sqrtf(far)) / (g_far * NAME_FADE);
		t->rgba = (tag_colour(e) & ~0xFFu) |
			  (u32)(fminf(1.0f, fmaxf(0.0f, fade)) * 255.0f);
		t->cursor = i == g_target;
		snprintf(t->name, sizeof(t->name), "%s", name);
	}
}

/*
 * names() in the world, the farthest first. The foot of a name's letters
 * is where the HUD put it: px + 2 pixels over the head, less the font's
 * line of 16 texels at px / TAG_LETTER pixels a texel. The second eye
 * (eye 1) draws the same names through its own projection.
 */
static void draw_names(const C3D_Mtx *proj, int eye)
{
	for (int i = 1; i < g_ntags; ++i)
		for (int j = i; j > 0 && g_tags[j].depth > g_tags[j - 1].depth;
		     --j) {
			struct tag t = g_tags[j];

			g_tags[j] = g_tags[j - 1];
			g_tags[j - 1] = t;
		}
	if (!eye)
		tags_begin();
	for (int i = 0; i < g_ntags; ++i) {
		const struct tag *t = &g_tags[i];
		float pixel = t->depth / FOCAL,
		      unit = pixel * t->px / TAG_LETTER;
		float foot[3] = { t->head[0],
				  t->head[1] + (t->px + 2.0f) * pixel -
					  16.0f * unit,
				  t->head[2] };

		if (t->name[0] && t->rgba & 0xFF)
			tags_add(t->name, foot, unit, t->rgba);
	}
	C3D_BindProgram(&g_prog);
	set_attributes();
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_proj, proj);
	/*
	 * Names are drawn with fog on. On the console, names drawn with it
	 * off left the next frame's floor fogged in a band (Norg). Azahar
	 * never showed it.
	 */
	fog(1);
	tags_draw();
	fog(0);
	g_comb = -1;
}

/* the target's cursor, its point at x, y: px tall */
static void tag_cursor(float x, float y, float px)
{
	int h = (int)(px * 0.8f);

	for (int r = 0; r < h; ++r) {
		float half = (h - r) * 0.55f;

		ui_fill(x - half, y - h + r, x + half, y - h + r + 1,
			0xF0E0C0FFu);
		if (half > 2.0f)
			ui_fill(x - half + 1.5f, y - h + r, x + half - 1.5f,
				y - h + r + 1, 0xE8A060FFu);
	}
}

/* the target's cursor over its name, or over its head when it has none */
static void tag_cursors(void)
{
	for (int i = 0; i < g_ntags; ++i) {
		const struct tag *t = &g_tags[i];
		float y = t->y - t->px - 2.0f;

		if (t->cursor)
			tag_cursor(t->x, t->name[0] ? y - 2.0f : t->y, t->px);
	}
}

/*
 * The game's own maps (tools/maps3ds.py's maps/): the image of the map
 * the floor under us is on, as the collision mesh numbers it, and the
 * marks where the game puts them on its 512 texel square, zoomed and
 * dragged (gmap_touch()).
 */
#define GMAP_SIZE 512
#define GMAP_NAME "gamemap"
struct game_map {
	u16 zone, item;
	u8 number, scale;
	s16 ox, oy;
};
static struct game_map *g_gmaps;
static u32 g_ngmaps;
static C3D_Tex g_gmap_tex;
static const struct game_map *g_gmap; /* the one in g_gmap_tex */
static int g_gmap_close = 1; /* the map opens zoomed in */
static int g_gmap_pick = -1; /* a map of the zone's picked, or -1: ours */
static int g_pack_zone, g_ui;

static const struct game_map *game_map(int zone, int number)
{
	static int loaded;

	if (!loaded) {
		size_t size = 0;
		u8 *f = read_all(DATA_FILE("maps/maps.bin"), &size, 0);
		u32 n;

		loaded = 1;
		if (f && size >= 12 && !memcmp(f, "XM3M0001", 8)) {
			memcpy(&n, f + 8, 4);
			if (12 + (size_t)n * sizeof(*g_gmaps) <= size) {
				g_gmaps = malloc(n * sizeof(*g_gmaps));
				if (g_gmaps) {
					memcpy(g_gmaps, f + 12,
					       n * sizeof(*g_gmaps));
					g_ngmaps = n;
				}
			}
		}
		free(f);
	}
	for (u32 i = 0; i < g_ngmaps; ++i)
		if (g_gmaps[i].zone == zone && g_gmaps[i].number == number)
			return &g_gmaps[i];
	return NULL;
}

/*
 * The map's texture is kept from one map to the next while their sizes
 * match, and the file is read straight into it: a fresh 700 KB block
 * each time failed once memory was cut up, and the map was lost till
 * a restart. A map that fails is tried again after GMAP_RETRY_MS.
 */
#define GMAP_RETRY_MS 3000

static int gmap_texture(const u32 t[5])
{
	static u32 w, h, levels;

	if (g_gmap_tex.data && w == t[1] && h == t[2] && levels == t[3])
		return 1;
	if (g_gmap_tex.data)
		C3D_TexDelete(&g_gmap_tex);
	memset(&g_gmap_tex, 0, sizeof(g_gmap_tex));
	w = h = levels = 0;
	if (t[3] > 1 ? !C3D_TexInitMipmap(&g_gmap_tex, t[1], t[2], GPU_RGB565) :
		       !C3D_TexInit(&g_gmap_tex, t[1], t[2], GPU_RGB565))
		return 0;
	w = t[1];
	h = t[2];
	levels = t[3];
	return 1;
}

/* m's image in g_gmap_tex: 0 when it cannot be read */
static int game_map_load(const struct game_map *m)
{
	static const struct game_map *failed;
	static u64 failed_at;
	char path[64];
	const char *why = NULL;
	FILE *f;
	u32 t[5], room;

	if (m == g_gmap)
		return 1;
	if (m == failed && osGetTime() - failed_at < GMAP_RETRY_MS)
		return 0;
	if (g_gmap) {
		ui_texture(GMAP_NAME, NULL, 0, 0);
		g_gmap = NULL;
	}
	data_path(path, sizeof(path), "maps/%u_%u.tex", m->zone, m->number);
	io_lock();
	f = fopen(path, "rb");
	if (!f || fread(t, 4, 5, f) != 5)
		why = "no file";
	else if (!gmap_texture(t))
		why = "no room for its texture";
	if (!why) {
		room = C3D_TexCalcTotalSize(g_gmap_tex.size,
					    g_gmap_tex.maxLevel);
		fread(g_gmap_tex.data, 1, t[4] < room ? t[4] : room, f);
	}
	if (f)
		fclose(f);
	io_unlock();
	if (why) {
		if (m != failed)
			log_line("map %u_%u: %s, %lu KB linear free\n", m->zone,
				 m->number, why,
				 (unsigned long)(linearSpaceFree() / 1024));
		failed = m;
		failed_at = osGetTime();
		return 0;
	}
	C3D_TexFlush(&g_gmap_tex);
	C3D_TexSetFilter(&g_gmap_tex, GPU_LINEAR, GPU_LINEAR);
	if (t[3] > 1)
		C3D_TexSetFilterMipmap(&g_gmap_tex, GPU_LINEAR);
	ui_texture(GMAP_NAME, &g_gmap_tex, t[1], t[2]);
	g_gmap = m;
	failed = NULL;
	return 1;
}

/* where place p is on map m's image, as the game works it out */
static void game_map_texel(const struct game_map *m, const float p[3], float *x,
			   float *y)
{
	*x = (float)((int)(p[0] * m->scale / 5.0f + 0.5f) - m->ox);
	*y = (float)(-(int)(p[2] * m->scale / 5.0f + 0.5f) - m->oy);
}

/*
 * The map's zoom (texels to a pixel, GMAP_WHOLE the whole map) and
 * where its middle is; it follows us till dragged, and Recenter brings
 * it back, to our own map from another. Maps lists the maps we may look
 * at, as the game's Change Map: the zone's, and those whose key item we
 * have. The tabs stay under it (GMAP_H is TABS_Y), and the grid's letters
 * and numbers along its top and left, ours lit.
 */
static const float g_gmap_zooms[] = { 0.46875f, 0.75f, 1.0f, 1.5f, 2.0f };
#define GMAP_WHOLE 0
#define GMAP_CLOSE 2
#define GMAP_LIST_ROWS 9
#define GMAP_ROW_H 22
#define GMAP_BUTTON_X 252.0f
#define GMAP_BUTTON_W 64.0f
#define GMAP_H 216
#define GMAP_EDGE 14.0f /* the grid's guide along the top and left */
/* the game's grid: squares of 32 texels from 16 in, A to O and 1 to 15 */
#define GMAP_SQUARE 32.0f
#define GMAP_SQUARES 15
#define GMAP_BUTTON_H 26.0f
#define GMAP_DRAG 4
enum {
	GB_IN,
	GB_OUT,
	GB_CENTER,
	GB_MAPS,
	GB_FIND,
	GB_PIN,
	GB_DRAW,
	GMAP_BUTTONS
};
static const char *const g_gmap_button[GMAP_BUTTONS] = {
	"+", "-", "Recenter", "Maps", "Find", "Pin", "Draw",
};
static int g_gmap_zoom = -1; /* -1 till the config says */
static int g_gmap_follow = 1;
static float g_gmap_mid[2];
/* the places events marked (event_map()) */
#define EVENT_MARKERS 16
static struct ev_marker g_markers[EVENT_MARKERS];
static int g_nmarkers;
static int g_gmap_zone = -1; /* a zone's map picked, or -1: ours */
/*
 * The Maps list: first its groups (this area, then each region), then a
 * group's maps under a row back to the groups. g_gmap_at is the D-pad's
 * row.
 */
#define GMAP_HERE (-1)
#define GMAP_OTHER 255
#define GMAP_BACK (-1)
static int g_gmap_list, g_gmap_list_top, g_gmap_at;
static int g_gmap_group = -2; /* the group open, or -2 for the groups */
static int g_gmap_rows[256]; /* a group, or a map's place in g_gmaps */
static int g_gmap_nrows;

/*
 * Our own marks on the game's maps: pins and drawn strokes in the map's
 * texels, by zone and map, kept for each character in NOTES_DIR/<its
 * id>.bin: records of the zone (16 bits), the map and the kind (a byte
 * each), how many points (16 bits), then each point's x and y (16 bits).
 */
#define NOTES_DIR "sdmc:/3ds/xinet/notes"
#define MARKS 512
#define MARK_POINTS 16384
#define PIN_REACH 6.0f /* a tap this near a pin, in pixels, takes it */
enum { MARK_PIN, MARK_STROKE };
struct mark {
	u16 zone;
	u8 number, kind;
	u16 first, n;
};
static struct mark g_marks[MARKS];
static int g_nmarks, g_npoints;
static u16 g_point[MARK_POINTS][2];
static u32 g_marks_of = 0xFFFFFFFFu; /* the character whose they are */

static void marks_path(char *path, size_t size)
{
	snprintf(path, size, NOTES_DIR "/%lu.bin",
		 (unsigned long)(g_zone.login ? g_zone.login->character : 0));
}

/* the character's marks, read once they are wanted */
static void marks_load(void)
{
	u32 who = g_zone.login ? g_zone.login->character : 0;
	char path[64];
	size_t size = 0, at = 0;
	u8 *f;

	if (who == g_marks_of)
		return;
	g_marks_of = who;
	g_nmarks = g_npoints = 0;
	marks_path(path, sizeof(path));
	f = read_all(path, &size, 0);
	while (f && at + 6 <= size && g_nmarks < MARKS) {
		struct mark *m = &g_marks[g_nmarks];
		u16 n;

		memcpy(&m->zone, f + at, 2);
		m->number = f[at + 2];
		m->kind = f[at + 3];
		memcpy(&n, f + at + 4, 2);
		at += 6;
		if (at + 4u * n > size || g_npoints + n > MARK_POINTS)
			break;
		m->first = (u16)g_npoints;
		m->n = n;
		memcpy(g_point[g_npoints], f + at, 4u * n);
		g_npoints += n;
		at += 4u * n;
		++g_nmarks;
	}
	free(f);
}

static void marks_save(void)
{
	char path[64];
	FILE *f;

	mkdir(NOTES_DIR, 0777);
	marks_path(path, sizeof(path));
	f = fopen(path, "wb");
	if (!f)
		return;
	for (int i = 0; i < g_nmarks; ++i) {
		const struct mark *m = &g_marks[i];

		fwrite(&m->zone, 2, 1, f);
		fwrite(&m->number, 1, 1, f);
		fwrite(&m->kind, 1, 1, f);
		fwrite(&m->n, 2, 1, f);
		fwrite(g_point[m->first], 4, m->n, f);
	}
	fclose(f);
}

/* a new mark at texel x, y: its place, or -1 when there is no room */
static int mark_add(u16 zone, u8 number, u8 kind, float x, float y)
{
	struct mark *m;

	if (g_nmarks == MARKS || g_npoints == MARK_POINTS)
		return -1;
	m = &g_marks[g_nmarks];
	m->zone = zone;
	m->number = number;
	m->kind = kind;
	m->first = (u16)g_npoints;
	m->n = 1;
	g_point[g_npoints][0] = (u16)x;
	g_point[g_npoints++][1] = (u16)y;
	return g_nmarks++;
}

/* a point onto the last mark, a stroke */
static void mark_point(float x, float y)
{
	struct mark *m;

	if (!g_nmarks || g_npoints == MARK_POINTS)
		return;
	m = &g_marks[g_nmarks - 1];
	if (m->n == 0xFFFF)
		return;
	g_point[g_npoints][0] = (u16)x;
	g_point[g_npoints++][1] = (u16)y;
	++m->n;
}

static void mark_remove(int i)
{
	struct mark *m = &g_marks[i];
	int first = m->first, n = m->n;

	memmove(g_point[first], g_point[first + n],
		sizeof(g_point[0]) * (g_npoints - first - n));
	g_npoints -= n;
	memmove(m, m + 1, sizeof(*m) * (g_nmarks - i - 1));
	--g_nmarks;
	for (int k = 0; k < g_nmarks; ++k)
		if (g_marks[k].first > first)
			g_marks[k].first -= (u16)n;
}

/* every mark on map number of zone gone */
static void marks_clear(u16 zone, u8 number)
{
	for (int i = g_nmarks - 1; i >= 0; --i)
		if (g_marks[i].zone == zone && g_marks[i].number == number)
			mark_remove(i);
	marks_save();
}

/*
 * The map as last drawn: where its texel 0, 0 is on the screen, its
 * zoom, and which it is, for a tap's texel
 */
static float g_gmap_x0, g_gmap_y0, g_gmap_scale = 1.0f;
static const struct game_map *g_gmap_shown;
/* 0 the map moves under a drag; GB_PIN or GB_DRAW, what a touch marks */
static int g_gmap_mode;
/* the map was opened from a guide's link: B goes back to it */
static int g_map_from_guide;

/* the pin within PIN_REACH of a tap at texel x, y, or -1 */
static int pin_at(float x, float y)
{
	float reach = PIN_REACH / g_gmap_scale;

	for (int i = 0; g_gmap_shown && i < g_nmarks; ++i) {
		const struct mark *m = &g_marks[i];

		if (m->kind == MARK_PIN && m->zone == g_gmap_shown->zone &&
		    m->number == g_gmap_shown->number &&
		    fabsf(g_point[m->first][0] - x) <= reach &&
		    fabsf(g_point[m->first][1] - y) <= reach)
			return i;
	}
	return -1;
}

/* the marks on map m, from x0, y0 at zoom k */
static void draw_marks(const struct game_map *m, float x0, float y0, float k)
{
	for (int i = 0; i < g_nmarks; ++i) {
		const struct mark *w = &g_marks[i];
		const u16 *p = g_point[w->first];

		if (w->zone != m->zone || w->number != m->number)
			continue;
		if (w->kind == MARK_PIN) {
			float x = x0 + p[0] * k, y = y0 + p[1] * k;

			ui_fill(x - 4, y - 1, x + 4, y + 1, 0x000000FFu);
			ui_fill(x - 1, y - 4, x + 1, y + 4, 0x000000FFu);
			ui_fill(x - 3, y - 3, x + 3, y + 3, 0xFFC830FFu);
			ui_fill(x - 1, y - 1, x + 1, y + 1, 0x804000FFu);
			continue;
		}
		for (int j = 0; j < w->n; ++j) {
			const u16 *a = j ? g_point[w->first + j - 1] : p;
			const u16 *b = g_point[w->first + j];
			float dx = (b[0] - a[0]) * k, dy = (b[1] - a[1]) * k;
			int steps = (int)(sqrtf(dx * dx + dy * dy) / 1.5f) + 1;

			for (int s = 0; s < steps; ++s) {
				float x = x0 + a[0] * k + dx * s / steps;
				float y = y0 + a[1] * k + dy * s / steps;

				ui_fill(x - 1, y - 1, x + 1, y + 1,
					0xE83030FFu);
			}
		}
	}
}

static const char *map_zone_name(u16 zone);
static void draw_tab_row(void);

/* a triangle filled a pixel row at a time, as the UI draws rectangles */
static void fill_tri(const float p[3][2], u32 rgba)
{
	float top = fminf(p[0][1], fminf(p[1][1], p[2][1]));
	float bottom = fmaxf(p[0][1], fmaxf(p[1][1], p[2][1]));

	for (float y = floorf(top) + 0.5f; y < bottom; y += 1.0f) {
		float lo = 1e9f, hi = -1e9f;

		for (int i = 0; i < 3; ++i) {
			const float *a = p[i], *b = p[(i + 1) % 3];
			float x;

			if ((y < a[1]) == (y < b[1]))
				continue;
			x = a[0] + (y - a[1]) * (b[0] - a[0]) / (b[1] - a[1]);
			lo = fminf(lo, x);
			hi = fmaxf(hi, x);
		}
		if (hi > lo)
			ui_fill(lo, y - 0.5f, hi, y + 0.5f, rgba);
	}
}

/*
 * Us on the map: an arrowhead at x, y pointing the way we face, which
 * on the map is (cos h, sin h) for the facing (cos h, -sin h) in x, z
 */
static void map_me(float x, float y, float h)
{
	float dx = cosf(h), dy = sinf(h);

	for (int outline = 1; outline >= 0; --outline) {
		float g = outline ? 1.6f : 0.0f;
		float tip = 7.0f + g, back = 5.0f + g, side = 5.0f + g;
		float notch = 1.5f - g * 0.5f;
		float wing[2][3][2];

		for (int s = 0; s < 2; ++s) {
			float n = s ? 1.0f : -1.0f;

			wing[s][0][0] = x + dx * tip;
			wing[s][0][1] = y + dy * tip;
			wing[s][1][0] = x - dx * back - dy * side * n;
			wing[s][1][1] = y - dy * back + dx * side * n;
			wing[s][2][0] = x - dx * notch;
			wing[s][2][1] = y - dy * notch;
			fill_tri((const float (*)[2])wing[s],
				 outline ? 0x000000FFu : 0xFF3030FFu);
		}
	}
}

/* the Wayfinder's route to the first pin's step (way_update) */
#define WAY_LEGS 16
static struct way_leg g_way[WAY_LEGS];
static int g_nway;
static struct way_target g_way_to;
#define WAY_COLOUR 0x88D8FFFFu
#define WAY_DOT 5.0f /* pixels between the route's dots */

/* a dotted line on the map from a to b, in pixels */
static void way_dots(float ax, float ay, float bx, float by)
{
	float len = sqrtf((bx - ax) * (bx - ax) + (by - ay) * (by - ay));
	int n = (int)(len / WAY_DOT);

	for (int i = 0; i <= n; ++i) {
		float t = n ? (float)i / n : 0.0f;
		float x = ax + (bx - ax) * t, y = ay + (by - ay) * t;

		ui_fill(x - 1.5f, y - 1.5f, x + 1.5f, y + 1.5f, 0x000000FFu);
		ui_fill(x - 1.0f, y - 1.0f, x + 1.0f, y + 1.0f, WAY_COLOUR);
	}
}

/*
 * The route's legs on foot in our zone on its map (k pixels a texel,
 * the map's corner at x0, y0), from us; a ring where it leaves the zone
 * or reaches the target
 */
static void way_on_map(const struct game_map *m, float x0, float y0, float k)
{
	static float ground[WAYGRID_POINTS][2];
	float from[2], to[2], asked[2];
	int nground = waygrid_path(ground, asked);

	game_map_texel(m, g_me, &from[0], &from[1]);
	for (int i = 0; i < g_nway; ++i) {
		const struct way_leg *l = &g_way[i];
		float end[3] = { l->to_x, 0.0f, l->to_z };

		if (l->how != WAY_WALK || l->zone != g_zone.zone)
			break;
		/* the first leg along the ground once its path is found */
		for (int g = 1; !i && g + 1 < nground && asked[0] == l->to_x &&
				asked[1] == l->to_z;
		     ++g) {
			float p[3] = { ground[g][0], 0.0f, ground[g][1] };

			game_map_texel(m, p, &to[0], &to[1]);
			way_dots(x0 + from[0] * k, y0 + from[1] * k,
				 x0 + to[0] * k, y0 + to[1] * k);
			from[0] = to[0];
			from[1] = to[1];
		}
		game_map_texel(m, end, &to[0], &to[1]);
		way_dots(x0 + from[0] * k, y0 + from[1] * k, x0 + to[0] * k,
			 y0 + to[1] * k);
		from[0] = to[0];
		from[1] = to[1];
		ui_fill(x0 + to[0] * k - 4, y0 + to[1] * k - 4,
			x0 + to[0] * k + 4, y0 + to[1] * k + 4, 0x000000FFu);
		ui_fill(x0 + to[0] * k - 3, y0 + to[1] * k - 3,
			x0 + to[0] * k + 3, y0 + to[1] * k + 3, WAY_COLOUR);
	}
}

/* an arrow of rectangles, its point at x, y: 1 pointing down, 0 right */
static void gmap_arrow(float x, float y, int down, u32 rgba)
{
	for (int i = 0; i < 4; ++i)
		if (down)
			ui_fill(x - i - 1, y - i - 1, x + i + 1, y - i, rgba);
		else
			ui_fill(x - i - 1, y - i - 1, x - i, y + i + 1, rgba);
}

/*
 * The grid's guide: each column's letter along the top, each row's
 * number down the left, where the map puts them; ours lit, an arrow at
 * each (mx, my our texel; ours 0 when we are not on this map)
 */
static void gmap_guide(float x0, float y0, float k, float mx, float my,
		       int ours)
{
	int col = (int)floorf((mx - 16.0f) / GMAP_SQUARE);
	int row = (int)floorf((my - 16.0f) / GMAP_SQUARE);

	ui_fill(0, 0, UI_W, GMAP_EDGE, 0x000000A0u);
	ui_fill(0, GMAP_EDGE, GMAP_EDGE, GMAP_H, 0x000000A0u);
	for (int c = 0; c < GMAP_SQUARES; ++c) {
		float x = x0 + (16.0f + GMAP_SQUARE * (c + 0.5f)) * k;
		float y = y0 + (16.0f + GMAP_SQUARE * (c + 0.5f)) * k;
		int lit_col = ours && c == col, lit_row = ours && c == row;
		char a[4];

		snprintf(a, sizeof(a), "%c", 'A' + c);
		if (x > GMAP_EDGE && x < UI_W - 4)
			ui_print_small(x - ui_small_width(a) / 2, 0, a,
				       lit_col ? UI_GOLD : UI_WHITE);
		if (lit_col && x > GMAP_EDGE)
			gmap_arrow(x, GMAP_EDGE + 5, 1, UI_GOLD);
		snprintf(a, sizeof(a), "%d", c + 1);
		if (y > GMAP_EDGE + 4 && y < GMAP_H - 4)
			ui_print_small(GMAP_EDGE / 2 - ui_small_width(a) / 2,
				       y - 6, a, lit_row ? UI_GOLD : UI_WHITE);
		if (lit_row && y > GMAP_EDGE)
			gmap_arrow(GMAP_EDGE + 5, y, 0, UI_GOLD);
	}
}

static int have_key_item(u16 id)
{
	u32 t = id / 512u, k = id % 512u;

	return t < XI_KEY_TABLES && g_zone.key_items[t][k >> 3] >> (k & 7) & 1;
}

/*
 * A map's group, or -2 when we may not look at it: the zone's maps are
 * ours to look at, and others' when we hold their key item
 */
static int gmap_group(const struct game_map *m)
{
	int r;

	if (m->zone == g_pack_zone)
		return GMAP_HERE;
	if (!m->item || !have_key_item(m->item))
		return -2;
	r = zone_region(m->zone);
	return r < 0 ? GMAP_OTHER : r;
}

static const char *gmap_group_name(int group)
{
	return group == GMAP_HERE  ? "This area" :
	       group == GMAP_OTHER ? "Other" :
				     sg_region_name(group);
}

/* the groups that have maps, or the open group's maps */
static void gmap_list_make(void)
{
	g_gmap_nrows = 0;
	g_gmap_list_top = g_gmap_at = 0;
	if (g_gmap_group != -2) {
		g_gmap_rows[g_gmap_nrows++] = GMAP_BACK;
		for (u32 i = 0; i < g_ngmaps && g_gmap_nrows < 256; ++i)
			if (gmap_group(&g_gmaps[i]) == g_gmap_group)
				g_gmap_rows[g_gmap_nrows++] = (int)i;
		return;
	}
	for (int g = GMAP_HERE; g <= GMAP_OTHER && g_gmap_nrows < 256; ++g)
		for (u32 i = 0; i < g_ngmaps; ++i)
			if (gmap_group(&g_gmaps[i]) == g) {
				g_gmap_rows[g_gmap_nrows++] = g;
				break;
			}
}

/* the rows' count of maps in group g */
static int gmap_group_size(int g)
{
	int n = 0;

	for (u32 i = 0; i < g_ngmaps; ++i)
		n += gmap_group(&g_gmaps[i]) == g;
	return n;
}

/* the list's row at: a group opened, back to the groups, or a map shown */
static void gmap_list_pick(int at)
{
	const struct game_map *g;

	if (at < 0 || at >= g_gmap_nrows)
		return;
	if (g_gmap_group == -2) {
		g_gmap_group = g_gmap_rows[at];
		gmap_list_make();
		return;
	}
	if (g_gmap_rows[at] == GMAP_BACK) {
		g_gmap_group = -2;
		gmap_list_make();
		return;
	}
	g = &g_gmaps[g_gmap_rows[at]];
	g_gmap_zone = g->zone;
	g_gmap_pick = g->number;
	g_gmap_follow = 1;
	g_gmap_list = 0;
}

/* the D-pad's row kept within the rows shown */
static void gmap_list_scroll(void)
{
	if (g_gmap_at < g_gmap_list_top)
		g_gmap_list_top = g_gmap_at;
	if (g_gmap_at >= g_gmap_list_top + GMAP_LIST_ROWS)
		g_gmap_list_top = g_gmap_at - GMAP_LIST_ROWS + 1;
}

static float gmap_k(void)
{
	if (g_gmap_zoom < 0)
		g_gmap_zoom = g_gmap_close ? GMAP_CLOSE : GMAP_WHOLE;
	return g_gmap_zooms[g_gmap_zoom];
}

/* button b's box: + and - share the first row, half each */
static void gmap_button_box(int b, float *x0, float *x1, float *y0, float *y1)
{
	int row = b <= GB_OUT ? 0 : b - 1;

	*y0 = 30.0f + row * (GMAP_BUTTON_H + 4.0f);
	*y1 = *y0 + GMAP_BUTTON_H;
	*x0 = GMAP_BUTTON_X +
	      (b == GB_OUT ? GMAP_BUTTON_W / 2.0f + 1.0f : 0.0f);
	*x1 = GMAP_BUTTON_X +
	      (b == GB_IN ? GMAP_BUTTON_W / 2.0f - 1.0f : GMAP_BUTTON_W);
}

/*
 * Find, the Wayfinder's search (way_search()), over the map: what is
 * typed with the keyboard under it, and the places it names, best
 * first. With nothing typed, the kinds of place (g_wf_chips), each
 * listing its places nearest first. The place picked is where the
 * Wayfinder goes (way_set_found()) till we reach it.
 */
#define WF_MOST 40
#define WF_ROWS_TYPING 4
#define WF_ROWS 8
#define WF_ROWS_Y 26
#define WF_KB_Y 118
enum { WF_SHUT, WF_TYPING, WF_LISTED };
static int g_wf, g_wf_at, g_wf_top, g_wf_n, g_wf_chip = -1;
static int g_wf_rows[WF_MOST];
static char g_wf_query[64];
static const struct {
	const char *name;
	int kind, tags;
} g_wf_chips[] = {
	{ "Home points", PLACE_HOME_POINT, 0 },
	{ "Survival guides", PLACE_GUIDE, 0 },
	{ "Airships and ferries", PLACE_DOCK, 0 },
	{ "Chocobo stables", PLACE_STABLE, 0 },
	{ "Waypoints", PLACE_WAYPOINT, 0 },
	{ "Shops", 0, TAG_SHOP },
	{ "Guilds", 0, TAG_GUILD },
	{ "Moogles", 0, TAG_MOOGLE },
	{ "Auction counters", 0, TAG_AUCTION },
};
#define WF_CHIPS ((int)ARRAY_SIZE(g_wf_chips))

static void way_ready(void);
static void say_long(const char *line);
static int g_tab_dirty;

/* the chips show while nothing is typed and none is open */
static int wf_chips_shown(void)
{
	return g_wf_chip < 0 && !g_wf_query[0];
}

static int wf_count(void)
{
	return wf_chips_shown() ? WF_CHIPS : g_wf_n;
}

static int wf_visible(void)
{
	return g_wf == WF_TYPING ? WF_ROWS_TYPING : WF_ROWS;
}

static void wf_find(void)
{
	int kind = g_wf_chip >= 0 ? g_wf_chips[g_wf_chip].kind : 0;
	int tags = g_wf_chip >= 0 ? g_wf_chips[g_wf_chip].tags : 0;

	g_wf_n = wf_chips_shown() ? 0 :
				    way_search(g_wf_chip >= 0 ? "" : g_wf_query,
					       kind, tags, g_zone.zone, g_me[0],
					       g_me[2], g_wf_rows, WF_MOST);
	g_wf_at = g_wf_top = 0;
}

static void wf_open(void)
{
	way_ready();
	g_wf = WF_TYPING;
	g_wf_chip = -1;
	g_wf_query[0] = 0;
	g_wf_n = g_wf_at = g_wf_top = 0;
	g_gmap_list = 0;
	g_gmap_mode = 0;
	kb_open(1);
}

static void wf_shut(void)
{
	if (g_wf == WF_TYPING)
		kb_close();
	g_wf = WF_SHUT;
}

/* row at picked: a chip lists its places, a place is where we go */
static void wf_pick(int at)
{
	struct way_place p;
	char line[96];

	if (at < 0 || at >= wf_count())
		return;
	if (wf_chips_shown()) {
		if (g_wf == WF_TYPING)
			kb_close();
		g_wf = WF_LISTED;
		g_wf_chip = at;
		wf_find();
		return;
	}
	way_set_found(g_wf_rows[at]);
	if (way_place(g_wf_rows[at], &p)) {
		snprintf(line, sizeof(line), "Wayfinder: to %s.", p.name);
		say_long(line);
	}
	wf_shut();
	g_tab_dirty = 1;
}

/* while typing: the places for what is typed so far */
static void wf_follow(void)
{
	if (g_wf != WF_TYPING || !strcmp(g_wf_query, kb_text()))
		return;
	snprintf(g_wf_query, sizeof(g_wf_query), "%s", kb_text());
	g_wf_chip = -1;
	wf_find();
}

static int wf_pad(u32 down)
{
	int n = wf_count();

	if (down & KEY_DUP && g_wf_at > 0)
		--g_wf_at;
	if (down & KEY_DDOWN && g_wf_at + 1 < n)
		++g_wf_at;
	if (g_wf_at < g_wf_top)
		g_wf_top = g_wf_at;
	if (g_wf_at >= g_wf_top + wf_visible())
		g_wf_top = g_wf_at - wf_visible() + 1;
	if (down & KEY_A)
		wf_pick(g_wf_at);
	else if (down & KEY_B)
		wf_shut();
	return !!(down & (KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT | KEY_A |
			  KEY_B));
}

static void wf_draw(void)
{
	int n = wf_count();
	float bottom = g_wf == WF_TYPING ? GMAP_H - 2 :
					   WF_ROWS_Y + WF_ROWS * GMAP_ROW_H;

	wf_follow();
	ui_fill(2, 2, UI_W - 2, bottom, 0x101828F0u);
	ui_print(8, 4, "Find:", UI_GOLD);
	ui_print(52, 4,
		 g_wf_chip >= 0 ? g_wf_chips[g_wf_chip].name : g_wf_query,
		 UI_WHITE);
	ui_print_small(UI_W - 76, 6, "A: go  B: shut", UI_GREY);
	for (int r = 0; r < wf_visible(); ++r) {
		int at = g_wf_top + r;
		float y = WF_ROWS_Y + r * GMAP_ROW_H;
		struct way_place p;
		char row[48], where[40];

		if (at >= n)
			break;
		if (at == g_wf_at)
			ui_fill(4, y - 2, UI_W - 4, y + GMAP_ROW_H - 4,
				0x806020D0u);
		if (wf_chips_shown()) {
			ui_print(10, y, g_wf_chips[at].name, UI_WHITE);
			continue;
		}
		if (!way_place(g_wf_rows[at], &p))
			continue;
		snprintf(row, sizeof(row), "%.26s", p.name);
		if (p.zone == g_zone.zone && p.kind != PLACE_ZONE)
			snprintf(where, sizeof(where), "%.0f'",
				 hypotf(p.x - g_me[0], p.z - g_me[2]));
		else
			snprintf(where, sizeof(where), "%.20s",
				 map_zone_name(p.zone));
		ui_print(10, y, row, UI_WHITE);
		ui_print_small(UI_W - 10 - ui_small_width(where), y + 2, where,
			       0x88D8FFFFu);
	}
	if (!n)
		ui_print(10, WF_ROWS_Y, "Nothing found.", UI_GREY);
	if (g_wf == WF_TYPING)
		kb_draw(8, WF_KB_Y, UI_W - 16, GMAP_H - 4 - WF_KB_Y);
}

/* the game's map, when it has one for where we stand: 1 when drawn */
static int render_game_map(void)
{
	static int number;
	const struct game_map *m;
	float k, x0, y0, x, y, mx, my, size;
	int on = col_map(g_me[0], g_me[1], g_me[2]);
	int ours = g_gmap_zone < 0 || g_gmap_zone == g_pack_zone;
	char square[16];

	if (on >= 0)
		number = on;
	m = game_map(g_pack_zone, number);
	if (!m && number)
		m = game_map(g_pack_zone, 0);
	if (g_gmap_pick >= 0)
		m = game_map(ours ? g_pack_zone : g_gmap_zone, g_gmap_pick);
	if (!m || !g_ui || !game_map_load(m))
		return 0;
	ours = m->zone == g_pack_zone;
	game_map_texel(m, g_me, &mx, &my);
	k = gmap_k();
	size = GMAP_SIZE * k;
	if (g_gmap_follow) {
		g_gmap_mid[0] = ours ? mx : GMAP_SIZE / 2.0f;
		g_gmap_mid[1] = ours ? my : GMAP_SIZE / 2.0f;
	}
	/* the map kept on the screen; one smaller than it, in its middle */
	x0 = size <= UI_W ?
		     (UI_W - size) / 2.0f :
		     fminf(fmaxf(UI_W / 2.0f - g_gmap_mid[0] * k, UI_W - size),
			   0.0f);
	y0 = size <= GMAP_H ? (GMAP_H - size) / 2.0f :
			      fminf(fmaxf(GMAP_H / 2.0f - g_gmap_mid[1] * k,
					  GMAP_H - size),
				    0.0f);
	ui_screen(UI_MAP);
	ui_clear();
	ui_image(x0, y0, x0 + size, y0 + size, GMAP_NAME, 0.0f, 0.0f,
		 (float)GMAP_SIZE, (float)GMAP_SIZE);
	g_gmap_x0 = x0;
	g_gmap_y0 = y0;
	g_gmap_scale = k;
	g_gmap_shown = m;
	marks_load();
	draw_marks(m, x0, y0, k);
	for (int i = 0; ours && i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		u32 rgba = i == g_target ? 0xFFFF00FFu :
			   crystal(e)	 ? 0x20E0FFFFu :
			   e->is_player	 ? 0x40A0FFFFu :
			   e->monster	 ? 0xF03030FFu :
					   0x40E040FFu;
		float r = i == g_target ? 3.0f : 2.0f;

		if (!e->seen || e->hidden || e->kind == XI_NONE ||
		    e->id == g_zone.login->character)
			continue;
		game_map_texel(m, e->pos, &x, &y);
		x = x0 + x * k;
		y = y0 + y * k;
		ui_fill(x - r, y - r, x + r, y + r, rgba);
	}
	for (int i = 0; i < g_nmarkers; ++i) {
		float p[3] = { g_markers[i].x, 0.0f, g_markers[i].z };
		float x, y;

		if (g_markers[i].zone != m->zone)
			continue;
		game_map_texel(m, p, &x, &y);
		x = x0 + x * k;
		y = y0 + y * k;
		ui_fill(x - 4, y - 4, x + 4, y + 4, 0x000000FFu);
		ui_fill(x - 3, y - 3, x + 3, y + 3, UI_GOLD);
		ui_print_small(x + 6, y - 6, g_markers[i].name, UI_GOLD);
	}
	x = x0 + mx * k;
	y = y0 + my * k;
	if (ours && m->number == number) {
		way_on_map(m, x0, y0, k);
		map_me(x, y, g_me_yaw);
		/* the square we are in, as the game names it: (F-8) */
		snprintf(square, sizeof(square), "(%c-%d)",
			 'A' + (int)floorf((mx - 16.0f) / 32.0f),
			 (int)floorf((my - 16.0f) / 32.0f) + 1);
	} else {
		snprintf(square, sizeof(square), "%.15s",
			 map_zone_name(m->zone));
	}
	gmap_guide(x0, y0, k, mx, my, ours && m->number == number);
	ui_fill(GMAP_EDGE + 2, GMAP_H - 22,
		GMAP_EDGE + 6 + ui_print_width(square), GMAP_H - 4,
		0x00000090u);
	ui_print(GMAP_EDGE + 4, GMAP_H - 21, square, UI_WHITE);
	for (int b = 0; b < GMAP_BUTTONS; ++b) {
		/* while marking, Maps clears the map's marks */
		const char *label = b == GB_MAPS && g_gmap_mode ?
					    "Clear" :
					    g_gmap_button[b];
		int lit = (b == GB_MAPS && g_gmap_list && !g_gmap_mode) ||
			  b == g_gmap_mode;
		float a0, a1, b0, b1;

		gmap_button_box(b, &a0, &a1, &b0, &b1);
		ui_fill(a0, b0, a1, b1, lit ? 0x806020D0u : 0x00000090u);
		ui_print(a0 + (a1 - a0 - ui_print_width(label)) / 2.0f,
			 b0 + 4.0f, label, UI_WHITE);
	}
	if (g_gmap_list) {
		ui_fill(4, 24, GMAP_BUTTON_X - 4,
			28 + GMAP_LIST_ROWS * GMAP_ROW_H, 0x101828E0u);
		for (int r = 0; r < GMAP_LIST_ROWS; ++r) {
			int at = g_gmap_list_top + r, k;
			const struct game_map *g = NULL;
			float y = 28 + r * GMAP_ROW_H;
			char row[40];

			if (at >= g_gmap_nrows)
				break;
			k = g_gmap_rows[at];
			if (at == g_gmap_at)
				ui_fill(6, y - 2, GMAP_BUTTON_X - 6,
					y + GMAP_ROW_H - 4, 0x806020D0u);
			if (g_gmap_group == -2) {
				snprintf(row, sizeof(row), "%.24s (%d)",
					 gmap_group_name(k),
					 gmap_group_size(k));
			} else if (k == GMAP_BACK) {
				snprintf(row, sizeof(row), "< %.24s",
					 gmap_group_name(g_gmap_group));
			} else {
				g = &g_gmaps[k];
				snprintf(row, sizeof(row), "%.24s %u",
					 map_zone_name(g->zone),
					 g->number + 1u);
			}
			ui_print(10, y, row,
				 g && g == m ? 0xFFE080FFu : UI_WHITE);
		}
		if (!g_gmap_nrows)
			ui_print(10, 28, "No maps.", UI_WHITE);
	}
	if (g_wf)
		wf_draw();
	ui_fill(0, GMAP_H, UI_W, UI_H, 0x18203CFFu);
	draw_tab_row();
	ui_screen(UI_BOTTOM);
	ui_render_map(g_map_target);
	return 1;
}

/* the grid square we stand in on our zone's map, "(F-8)"; 0 for none */
static int our_square(char *out, size_t size)
{
	static int number;
	const struct game_map *m;
	int on = col_map(g_me[0], g_me[1], g_me[2]);
	float mx, my;

	if (on >= 0)
		number = on;
	m = game_map(g_pack_zone, number);
	if (!m && number)
		m = game_map(g_pack_zone, 0);
	if (!m)
		return 0;
	game_map_texel(m, g_me, &mx, &my);
	snprintf(out, size, "(%c-%d)", 'A' + (int)floorf((mx - 16.0f) / 32.0f),
		 (int)floorf((my - 16.0f) / 32.0f) + 1);
	return 1;
}

/* a tap on the map: a button, or in the list a map to show */
static void gmap_tap(int px, int py)
{
	float a0, a1, b0, b1;

	if (py >= GMAP_H) /* the tabs' row */
		return;
	if (g_wf) {
		int r = (py - WF_ROWS_Y + 2) / GMAP_ROW_H;

		if (py >= WF_ROWS_Y - 2 && r < wf_visible())
			wf_pick(g_wf_top + r);
		return;
	}
	if (px >= GMAP_BUTTON_X) {
		for (int b = 0; b < GMAP_BUTTONS; ++b) {
			gmap_button_box(b, &a0, &a1, &b0, &b1);
			if (py < b0 || py >= b1 || px < a0 || px >= a1)
				continue;
			gmap_k();
			if (b == GB_IN &&
			    g_gmap_zoom + 1 < (int)ARRAY_SIZE(g_gmap_zooms))
				++g_gmap_zoom;
			else if (b == GB_OUT && g_gmap_zoom > 0)
				--g_gmap_zoom;
			else if (b == GB_CENTER) {
				/* back to our own map, on us */
				g_gmap_zone = -1;
				g_gmap_pick = -1;
				g_gmap_follow = 1;
			}
			if (b == GB_MAPS && g_gmap_mode && g_gmap_shown) {
				marks_clear(g_gmap_shown->zone,
					    g_gmap_shown->number);
			} else if (b == GB_MAPS) {
				g_gmap_list = !g_gmap_list;
				g_gmap_group = -2;
				if (g_gmap_list)
					gmap_list_make();
			}
			if (b == GB_FIND)
				wf_open();
			if (b == GB_PIN || b == GB_DRAW) {
				g_gmap_mode = g_gmap_mode == b ? 0 : b;
				g_gmap_list = 0;
			}
			return;
		}
		return;
	}
	if (g_gmap_mode == GB_PIN && !g_gmap_list && g_gmap_shown) {
		float x = (px - g_gmap_x0) / g_gmap_scale;
		float y = (py - g_gmap_y0) / g_gmap_scale;
		int at = pin_at(x, y);

		if (at >= 0)
			mark_remove(at);
		else if (x >= 0 && y >= 0 && x < GMAP_SIZE && y < GMAP_SIZE)
			mark_add(g_gmap_shown->zone, g_gmap_shown->number,
				 MARK_PIN, x, y);
		marks_save();
		return;
	}
	if (g_gmap_list && py >= 28)
		gmap_list_pick(g_gmap_list_top + (py - 28) / GMAP_ROW_H);
}

#define GMAP_PAN 4.0f /* pixels a frame the D-pad moves the map */

/*
 * The D-pad on the Map tab: with the list open, up and down choose a
 * row, A picks it and B goes back; else it moves the map. 1 when it took
 * the keys.
 */
static int gmap_pad(u32 down, u32 held)
{
	if (g_wf)
		return wf_pad(down);
	float k;

	if (g_gmap_list) {
		if (down & (KEY_DUP | KEY_DDOWN) && g_gmap_nrows) {
			g_gmap_at += down & KEY_DDOWN ? 1 : -1;
			g_gmap_at = (g_gmap_at + g_gmap_nrows) % g_gmap_nrows;
			gmap_list_scroll();
		}
		if (down & KEY_A)
			gmap_list_pick(g_gmap_at);
		if (down & KEY_B && g_gmap_group != -2) {
			g_gmap_group = -2;
			gmap_list_make();
		} else if (down & KEY_B) {
			g_gmap_list = 0;
		}
		return !!(down & (KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT |
				  KEY_A | KEY_B));
	}
	if (!(held & (KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT)))
		return 0;
	k = gmap_k();
	g_gmap_follow = 0;
	g_gmap_mid[0] += (held & KEY_DRIGHT ? GMAP_PAN :
			  held & KEY_DLEFT  ? -GMAP_PAN :
					      0.0f) /
			 k;
	g_gmap_mid[1] += (held & KEY_DDOWN ? GMAP_PAN :
			  held & KEY_DUP   ? -GMAP_PAN :
					     0.0f) /
			 k;
	g_gmap_mid[0] = fminf(fmaxf(g_gmap_mid[0], 0.0f), GMAP_SIZE);
	g_gmap_mid[1] = fminf(fmaxf(g_gmap_mid[1], 0.0f), GMAP_SIZE);
	return 1;
}

/*
 * The map's touches: a tap (let go where it began) taps; a drag moves
 * the map, or the list while it shows
 */
static void gmap_touch(void)
{
	static int held, moved, sx, sy, lx, ly, drawing;
	touchPosition t;

	if (!(keys_held() & KEY_TOUCH)) {
		if (held && !moved && !drawing)
			gmap_tap(sx, sy);
		if (drawing)
			marks_save();
		held = drawing = 0;
		return;
	}
	hidTouchRead(&t);
	if (!held && t.py >= GMAP_H)
		return; /* the tabs' (keys()) */
	/* Find's keys are kb_touches()'s */
	if (!held && g_wf == WF_TYPING && t.py >= WF_KB_Y)
		return;
	if (!held) {
		held = 1;
		moved = 0;
		sx = lx = t.px;
		sy = ly = t.py;
		return;
	}
	if (abs(t.px - sx) > GMAP_DRAG || abs(t.py - sy) > GMAP_DRAG)
		moved = 1;
	if (g_wf)
		return;
	if (moved && g_gmap_mode == GB_DRAW && !g_gmap_list && g_gmap_shown &&
	    sx < GMAP_BUTTON_X) {
		float x = (t.px - g_gmap_x0) / g_gmap_scale;
		float y = (t.py - g_gmap_y0) / g_gmap_scale;

		x = fminf(fmaxf(x, 0.0f), GMAP_SIZE - 1);
		y = fminf(fmaxf(y, 0.0f), GMAP_SIZE - 1);
		if (!drawing) {
			drawing = mark_add(g_gmap_shown->zone,
					   g_gmap_shown->number, MARK_STROKE,
					   (sx - g_gmap_x0) / g_gmap_scale,
					   (sy - g_gmap_y0) / g_gmap_scale) >=
				  0;
		}
		if (drawing && (abs(t.px - lx) >= 2 || abs(t.py - ly) >= 2)) {
			mark_point(x, y);
			lx = t.px;
			ly = t.py;
		}
		return;
	}
	if (moved && g_gmap_list) {
		int rows = (sy - t.py) / GMAP_ROW_H;
		int most = g_gmap_nrows - GMAP_LIST_ROWS;

		if (rows) {
			g_gmap_list_top += rows;
			sy -= rows * GMAP_ROW_H;
		}
		g_gmap_list_top = g_gmap_list_top > most ? most :
							   g_gmap_list_top;
		g_gmap_list_top = g_gmap_list_top < 0 ? 0 : g_gmap_list_top;
	} else if (moved) {
		float k = gmap_k();

		g_gmap_follow = 0;
		g_gmap_mid[0] -= (t.px - lx) / k;
		g_gmap_mid[1] -= (t.py - ly) / k;
		g_gmap_mid[0] = fminf(fmaxf(g_gmap_mid[0], 0.0f), GMAP_SIZE);
		g_gmap_mid[1] = fminf(fmaxf(g_gmap_mid[1], 0.0f), GMAP_SIZE);
	}
	lx = t.px;
	ly = t.py;
}

static void render_map(void)
{
	C3D_Mtx proj, view, vp;
	float w = MAP_HALF * 320.0f / 240.0f;
	C3D_FVec eye, at, up;
	u32 tris = 0;

	if (render_game_map())
		return;

	eye = FVec3_New(g_me[0], g_me[1] + MAP_ABOVE * g_up, g_me[2]);
	at = FVec3_New(g_me[0], g_me[1] - 100.0f * g_up, g_me[2]);
	/* north (+z) up, as the game's maps */
	up = FVec3_New(0.0f, 0.0f, 1.0f);
	Mtx_LookAt(&view, eye, at, up, true);
	Mtx_OrthoTilt(&proj, -w, w, -MAP_HALF, MAP_HALF, 0.0f, 200.0f, true);
	Mtx_Multiply(&vp, &proj, &view);

	C3D_RenderTargetClear(g_map_target, C3D_CLEAR_ALL, 0x202830FF, 0);
	C3D_FrameDrawOn(g_map_target);
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_proj, &proj);
	g_comb = -1;
	for (int pass = 0; pass < 2; ++pass) {
		set_pass(pass);
		for (u32 i = 0; i < g_head->ncell; ++i) {
			const struct pack_cell *c = &g_cells[i];

			if (g_geo[i].d > MAP_RANGE ||
			    state_of(&g_geo[i]) != GEO_IN || !visible(&vp, c))
				continue;
			g_geo[i].used = g_frame;
			for (u32 k = 0; k < c->far_count; ++k) {
				const struct pack_batch *b =
					&g_batches[c->far_first + k];

				if (!(b->flags & B_BLEND) == !pass)
					draw_batch(b, cell_base(i), &view,
						   &tris);
			}
		}
	}
	/* the markers over all, ours last */
	C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
	C3D_AlphaTest(false, GPU_ALWAYS, 0);
	C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE,
		       GPU_ZERO);
	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		u32 colour = i == g_target ? MAP_TARGET :
			     crystal(e)	   ? MAP_CRYSTAL :
			     e->is_player  ? MAP_PLAYER :
			     e->monster	   ? MAP_MONSTER :
					     MAP_NPC;

		if (!e->seen || e->hidden || e->kind == XI_NONE ||
		    e->id == g_zone.login->character)
			continue;
		marker(&view, e->pos, e->yaw,
		       i == g_target || crystal(e) ? 1.4f : 0.9f, colour);
	}
	marker(&view, g_me, g_me_yaw, 1.4f, MAP_ME);
	g_comb = -1;
}

/* the map on the bottom screen in place of the text, or the text back */
static void map_on(int on)
{
	static const short tri[3][8] = { { 2, 0, 0, 0, 0, 0, 0, 0 },
					 { -1, 0, 1, 0, 0, 0, 0, 0 },
					 { -1, 0, -1, 0, 0, 0, 0, 0 } };

	if (!g_map_target) {
		g_map_target = C3D_RenderTargetCreate(240, 320, GPU_RB_RGBA8,
						      GPU_RB_DEPTH24_STENCIL8);
		g_marker = linearAlloc(sizeof(tri));
		if (!g_map_target || !g_marker)
			return;
		memcpy(g_marker, tri, sizeof(tri));
		GSPGPU_FlushDataCache(g_marker, sizeof(tri));
	}
	if (on == g_map)
		return;
	if (on)
		ui_show(0);
	g_map = on;
	/*
	 * Unlinking the bottom screen unlinks whatever is on it. A page
	 * opened over the map has put the UI's target there, and it stays.
	 */
	if (g_map)
		C3D_RenderTargetSetOutput(g_map_target, GFX_BOTTOM, GFX_LEFT,
					  MAP_TRANSFER_FLAGS);
	else if (g_map_target->linked)
		C3D_RenderTargetSetOutput(NULL, GFX_BOTTOM, GFX_LEFT, 0);
}

/*
 * The bottom screen's tabs, named on its last row: one touched, SELECT
 * for the next, Y for the map and back. A tab's text goes to the screen
 * only while it shows (on_tab()), else to the console no screen shows;
 * text of no tab goes to the Debug tab's.
 */
enum { TAB_MAIN, TAB_MAP, TAB_CHAT, TAB_PARTY, TAB_LS, TAB_DEBUG, TABS };
static int g_tab, g_last_tab, g_main;

/*
 * Whether tab's console text is on the screen. Text no screen shows
 * is not printed: the console draws each letter, a log's rows take
 * tens of milliseconds, and set_tab() prints it all again.
 */
static int console_shows(int tab)
{
	return g_tab == tab && !g_main && !g_map && !ui_shown();
}

static void on_tab(int tab)
{
	consoleSelect(console_shows(tab) ? g_text : &g_hidden);
}

static void set_tab(int tab);

/*
 * Characters put together from their race and Look (gear.c), when
 * sdmc:/3ds/xinet has tools/gear3ds.py's files and a crowd.txt: a line
 * each, the race, the Look's 9 words, x, y, z and yaw
 * (gear3ds.py --crowd).
 */
/*
 * The players the zone server tells of, put together from their race and
 * Look (gear.c) and moved to where it says they are. Each frame, what the
 * server sent is taken without waiting. The sign-in is the one remembered
 * on this console, or typed in (platforms/3ds/net/session.c).
 */
static struct xi_login g_login;
static struct xi_huffman g_huffman;
static u32 g_player[XI_ENTITIES]; /* the id each entity was drawn as */
/* the id each one's mount was drawn as, 0 for none */
static u32 g_ridden[XI_ENTITIES];
/* each angler's rod as gear.c draws it (ROD_ID), 0 for none */
static u32 g_rod[XI_ENTITIES];
/* each sitter's chair as gear.c draws it (CHAIR_ID), 0 for none */
static u32 g_chair[XI_ENTITIES];
/* and its chair's number plus one, kept while it stands up */
static u8 g_chair_n[XI_ENTITIES];
/* whether each one aims a ranged attack, its last frame held */
static u8 g_aiming[XI_ENTITIES];
static u32 g_logged[XI_ENTITIES]; /* the id each entity was logged as */
/* the model each was drawn with, and whether its not being drawn is logged */
static u16 g_model_was[XI_ENTITIES];
static u8 g_unmade[XI_ENTITIES];
static FILE *g_log;

/* a line in sdmc:/3ds/xinet/zone_log.txt, which is kept short */
/*
 * The log's lines wait in memory, and a thread of its own writes them
 * every LOG_EVERY_MS: a write to the card waits for any other thread's
 * read, which can take hundreds of milliseconds. Lines past LOG_WAITING
 * bytes before the thread writes are lost.
 */
#define LOG_WAITING (32u << 10)
#define LOG_EVERY_MS 500
/*
 * For the first LOG_AT_ONCE_MS each line is written as it comes, so a
 * freeze while the first zone loads leaves its last line on the card
 */
#define LOG_AT_ONCE_MS 30000
static u64 g_log_opened;
static char g_log_wait[LOG_WAITING];
static u32 g_log_waits;
static LightLock g_log_lock;
static Thread g_log_writer;
static int g_log_quit; /* __atomic */

/* what waits written, by the writer and at the end */
static void log_write(void)
{
	static char out[LOG_WAITING];
	u32 n;

	LightLock_Lock(&g_log_lock);
	n = g_log_waits;
	memcpy(out, g_log_wait, n);
	g_log_waits = 0;
	LightLock_Unlock(&g_log_lock);
	if (n && g_log) {
		io_lock();
		fwrite(out, 1, n, g_log);
		fflush(g_log);
		io_unlock();
	}
}

static void log_writer(void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&g_log_quit, __ATOMIC_ACQUIRE)) {
		svcSleepThread(LOG_EVERY_MS * 1000000LL);
		log_write();
	}
}

static void log_close(void)
{
	if (g_log_writer) {
		__atomic_store_n(&g_log_quit, 1, __ATOMIC_RELEASE);
		threadJoin(g_log_writer, U64_MAX);
		threadFree(g_log_writer);
		g_log_writer = NULL;
	}
	log_write();
}

/* the most log_line() calls a run writes: about 2 MB, an hour or more */
#define LOG_CALLS 40000

void log_line(const char *fmt, ...)
{
	static u32 lines;
	char line[256];
	va_list ap;
	int n;

	/* the run before's log is kept beside this one's */
	if (!g_log) {
		s32 prio = 0x30;

		remove("sdmc:/3ds/xinet/zone_log_prev.txt");
		rename("sdmc:/3ds/xinet/zone_log.txt",
		       "sdmc:/3ds/xinet/zone_log_prev.txt");
		g_log = fopen("sdmc:/3ds/xinet/zone_log.txt", "w");
		g_log_opened = osGetTime();
		LightLock_Init(&g_log_lock);
		svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
		g_log_writer = threadCreate(log_writer, NULL, 32 * 1024,
					    prio + 1, -2, false);
	}
	if (!g_log || ++lines > LOG_CALLS)
		return;
	va_start(ap, fmt);
	n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n >= sizeof(line))
		n = sizeof(line) - 1;
	LightLock_Lock(&g_log_lock);
	if (g_log_waits + n <= LOG_WAITING) {
		memcpy(g_log_wait + g_log_waits, line, n);
		g_log_waits += n;
	}
	LightLock_Unlock(&g_log_lock);
	if (!g_log_writer || osGetTime() - g_log_opened < LOG_AT_ONCE_MS)
		log_write();
}

/*
 * How many of each message type the server sent since the sign-in. A
 * star marks a type no reader took. Logged at each zone change and at
 * the end, so a log cut short still has the counts.
 */
static void log_counts(const struct xi_zone *z)
{
	char line[200];
	int n = 0;

	for (int t = 0; t < 512; ++t) {
		if (!z->counts[t])
			continue;
		n += snprintf(line + n, sizeof(line) - n, " %03X:%lu%s", t,
			      z->counts[t],
			      z->unread[t >> 3] & 1 << (t & 7) ? "*" : "");
		if (n > (int)sizeof(line) - 24) {
			log_line("counts:%s\n", line);
			n = 0;
		}
	}
	if (n)
		log_line("counts:%s\n", line);
	log_line("largest packet %lu bytes, %lu reads failed (error %d)\n",
		 z->largest, z->recv_failed, z->recv_error);
}
/* characters drawn, and of the NPCs those in player gear and the others */
static u32 g_players, g_dressed, g_modelled, g_models_drawn;
static int g_net, g_placed;
/* placed, and not yet settled onto the floor the collision gives */
static int g_unsettled;
static u32 g_changes; /* the zone changes taken */
static u64 g_waited; /* when the wait for a zone was last logged */
static u32 g_moved; /* the times the server put us somewhere (0x065) */
static int g_pack_zone = -1; /* the zone the pack is for */
/* its pack could not be read: how often it was tried again, and when next */
#define PACK_TRIES 5
#define PACK_AGAIN_MS 2000
static int g_pack_tries;
static u64 g_pack_again;
/* where each entity was told to stand, and the height it is drawn at */
/*
 * Where each other entity is drawn: between the places the server last
 * gave (walk.c), on the ground under it (ground()).
 */

/*
 * How long each entity has stood where it was told: it runs until STILL
 * seconds of it, as it may reach its place a moment before the next one
 * comes, and a motion changed starts over.
 */
static float g_still[XI_ENTITIES];
/* each entity's status (xi_entity's) when last drawn, to see it die */
static u8 g_status[XI_ENTITIES];
/* doors and such, which are not drawn */
static u8 g_other_status[XI_ENTITIES];
#define STILL 0.25f

/*
 * Turns entity i to the server's facing, most of the way in about
 * 1 / TURN seconds, the shorter way round.
 */
#define TURN 10.0f

static void turn(int i, float to, int fresh, float dt)
{
	float d = remainderf(to - g_shown_yaw[i], 6.2831853f);

	if (fresh)
		g_shown_yaw[i] = to;
	else
		g_shown_yaw[i] += d * fminf(1.0f, TURN * dt);
}

/*
 * Actors on their marks for a scene (ev_mark()): each stays there while
 * the event runs, as the server's updates would move it back, and goes
 * back to where it was when the event ends. Our own character is moved
 * too, as the PC client moves it, and back again after.
 */
#define MARKED 16
static struct {
	int i;
	float pos[3], yaw, was[3], was_yaw;
	int turns;
} g_marked[MARKED];
static int g_nmarked;
/* our own mark: whether there is one, and where we stood before it */
static int g_self_marked;
static float g_self_was[3], g_self_was_yaw;

/* puts an actor on its mark; 0 when the zone has not sent it yet */
static int place_actor(const struct ev_mark *m)
{
	int i = -1, k;

	for (int j = 0; j < XI_ENTITIES && i < 0; ++j)
		if (g_zone.entity[j].seen && g_zone.entity[j].id == m->who)
			i = j;
	if (m->who == g_zone.login->character) {
		if (!g_self_marked) {
			g_self_marked = 1;
			memcpy(g_self_was, g_me, sizeof(g_me));
			g_self_was_yaw = g_me_yaw;
		}
		g_me[0] = m->pos[0];
		g_me[1] = ground(m->pos[0], m->pos[1], m->pos[2]);
		g_me[2] = m->pos[2];
		if (m->turns)
			g_me_yaw = m->yaw;
		/* a walk's last mark has no turn */
		g_self_walks = m->walks && m->turns;
		if (!m->walks)
			log_line("mark us at %.1f %.1f %.1f\n", m->pos[0],
				 m->pos[1], m->pos[2]);
		return 1;
	}
	if (i < 0)
		return 0;
	if (i == g_zone.self_index)
		return 1;
	for (k = 0; k < g_nmarked && g_marked[k].i != i; ++k)
		;
	if (k == g_nmarked) {
		if (k == MARKED)
			return 1;
		++g_nmarked;
		g_marked[k].i = i;
		memcpy(g_marked[k].was, g_zone.entity[i].pos, 12);
		g_marked[k].was_yaw = g_zone.entity[i].yaw;
		g_marked[k].turns = 0;
	}
	memcpy(g_marked[k].pos, m->pos, 12);
	/* a walk's end keeps the way the walk faced */
	if (m->turns || !m->walks) {
		g_marked[k].yaw = m->yaw;
		g_marked[k].turns = m->turns;
	}
	/* put there at once, not walked: the next glide() snaps */
	if (!m->walks)
		g_shown_ok[i] = 0;
	if (!m->walks)
		log_line("mark %lu at %.1f %.1f %.1f\n", (unsigned long)m->who,
			 m->pos[0], m->pos[1], m->pos[2]);
	return 1;
}

/* a marked actor holds the way the script turns it, not the mark's */
static void mark_turned(u32 who, float yaw)
{
	for (int k = 0; k < g_nmarked; ++k) {
		if (g_zone.entity[g_marked[k].i].id != who)
			continue;
		g_marked[k].yaw = yaw;
		g_marked[k].turns = 1;
	}
}

/* marks of actors asked for (xi_zone_entity()) and not here yet */
#define AWAITED 16
static struct ev_mark g_awaited[AWAITED];
static int g_nawaited;

static void keep_marks(int running)
{
	struct ev_mark m;

	for (int k = 0; k < g_nawaited;) {
		if (place_actor(&g_awaited[k]))
			g_awaited[k] = g_awaited[--g_nawaited];
		else
			++k;
	}
	while (ev_mark(&m)) {
		int k;

		if (place_actor(&m))
			continue;
		for (k = 0; k < g_nawaited && g_awaited[k].who != m.who; ++k)
			;
		if (k == AWAITED)
			continue;
		g_awaited[k] = m;
		if (k == g_nawaited)
			++g_nawaited;
	}
	for (int k = 0; k < g_nmarked; ++k) {
		struct xi_entity *e = &g_zone.entity[g_marked[k].i];

		if (running) {
			memcpy(e->pos, g_marked[k].pos, 12);
			if (g_marked[k].turns)
				e->yaw = g_marked[k].yaw;
		} else {
			memcpy(e->pos, g_marked[k].was, 12);
			e->yaw = g_marked[k].was_yaw;
			g_shown_ok[g_marked[k].i] = 0;
		}
	}
	if (!running && g_self_marked) {
		memcpy(g_me, g_self_was, sizeof(g_me));
		g_me_yaw = g_self_was_yaw;
		g_self_marked = 0;
	}
	if (!running)
		g_nmarked = g_nawaited = g_self_walks = 0;
}

/* 1 when the running scene has put entity i somewhere */
static int scene_placed(int i)
{
	for (int k = 0; k < g_nmarked; ++k)
		if (g_marked[k].i == i)
			return 1;
	return 0;
}

/* how fast each entity goes where it is drawn, units a second */
static float g_pace[XI_ENTITIES];
/* the server's height each entity's ground was found for */
static float g_ground_for[XI_ENTITIES];

/*
 * 1 while the entity moves toward its place (walk.c). The ground is
 * looked for again only when it moves: ground() can read collision
 * cells from the card, and most NPCs stand still.
 */
static int glide(int i, const struct xi_entity *e)
{
	float *s = g_shown[i], at[2];
	int moving;

	if (!g_shown_ok[i]) {
		s[0] = e->pos[0];
		s[2] = e->pos[2];
		s[1] = ground(s[0], e->pos[1], s[2]);
		g_ground_for[i] = e->pos[1];
		g_shown_ok[i] = 1;
		walk_reset(i, s[0], s[2]);
		return 0;
	}
	moving =
		walk_step(i, e->pos[0], e->pos[2], osGetTime(), at, &g_pace[i]);
	if (at[0] == s[0] && at[1] == s[2] && e->pos[1] == g_ground_for[i])
		return moving;
	s[0] = at[0];
	s[2] = at[1];
	s[1] = ground(s[0], s[1], s[2]);
	g_ground_for[i] = e->pos[1];
	return moving;
}

/*
 * The zone's surface under x, z nearest the height y, from the near
 * models of the cells around it; y itself when there is none. The game
 * stands its own character on the ground, and the server's height may
 * be off it.
 */
/* the height of triangle p over x, z, seen from above; 0 when not over */
static int over(float p[3][3], float x, float z, float *h)
{
	float d = (p[1][2] - p[2][2]) * (p[0][0] - p[2][0]) +
		  (p[2][0] - p[1][0]) * (p[0][2] - p[2][2]);
	float a, e;

	if (fabsf(d) < 1e-9f)
		return 0;
	a = ((p[1][2] - p[2][2]) * (x - p[2][0]) +
	     (p[2][0] - p[1][0]) * (z - p[2][2])) /
	    d;
	e = ((p[2][2] - p[0][2]) * (x - p[2][0]) +
	     (p[0][0] - p[2][0]) * (z - p[2][2])) /
	    d;
	if (a < 0.0f || e < 0.0f || a + e > 1.0f)
		return 0;
	*h = a * p[0][1] + e * p[1][1] + (1.0f - a - e) * p[2][1];
	return 1;
}

/* how flat the last ground() found is: 1 level, 0 a wall */
static float g_flat = 1.0f;

/* the up part of triangle p's unit normal, either way up */
static float flatness(float p[3][3])
{
	float u[3], v[3], n[3], l;

	for (int j = 0; j < 3; ++j) {
		u[j] = p[1][j] - p[0][j];
		v[j] = p[2][j] - p[0][j];
	}
	n[0] = u[1] * v[2] - u[2] * v[1];
	n[1] = u[2] * v[0] - u[0] * v[2];
	n[2] = u[0] * v[1] - u[1] * v[0];
	l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	return l > 0.0f ? fabsf(n[1]) / l : 1.0f;
}

/* the surface nearest the height y over x, z of one batch */
static void batch_ground(const struct pack_batch *b, const u8 *geo, float x,
			 float y, float z, float *best, float *gap)
{
	const s16 *v = (const s16 *)(geo + b->voff);
	const u16 *ix = (const u16 *)(geo + b->ioff);

	for (u32 t = 0; t + 2 < b->indices; t += 3) {
		float p[3][3], h;

		for (int n = 0; n < 3; ++n)
			for (int j = 0; j < 3; ++j)
				p[n][j] = b->org[j] +
					  b->scale * v[8 * ix[t + n] + j];
		if (over(p, x, z, &h) && fabsf(h - y) < *gap) {
			*gap = fabsf(h - y);
			*best = h;
			g_flat = flatness(p);
		}
	}
}

static float ground(float x, float y, float z)
{
	float best = y, gap = 1e30f;

	g_flat = 1.0f;
	/* the Mog House with no pack of its room: flat ground */
	if (town_hidden())
		return y;
	if (lift_floor(x, y, z, &best))
		return best;
	/* the game's own collision mesh, when the card has it */
	if (col_ready()) {
		col_floor(x, y, z, MAX_STEP, 1, &best);
		return best;
	}
	for (u32 i = 0; i < g_head->ncell; ++i) {
		const struct pack_cell *c = &g_cells[i];

		if (x < c->lo[0] || x > c->hi[0] || z < c->lo[2] ||
		    z > c->hi[2] || state_of(&g_geo[i]) != GEO_IN)
			continue;
		for (u32 k = 0; k < c->near_count; ++k) {
			const struct pack_batch *b =
				&g_batches[c->near_first + k];

			if (!(b->flags & B_BLEND))
				batch_ground(b, cell_base(i), x, y, z, &best,
					     &gap);
		}
	}
	return best;
}

/*
 * The first of a batch's triangles the segment a to a + d crosses, as a
 * part of d in *hit (Moller and Trumbore's test)
 */
static void batch_ray(const struct pack_batch *b, const u8 *geo,
		      const float a[3], const float d[3], float *hit)
{
	const s16 *v = (const s16 *)(geo + b->voff);
	const u16 *ix = (const u16 *)(geo + b->ioff);

	for (u32 t = 0; t + 2 < b->indices; t += 3) {
		float p[3][3], e1[3], e2[3], q[3], r[3], o[3], det, u, w, k;

		for (int n = 0; n < 3; ++n)
			for (int j = 0; j < 3; ++j)
				p[n][j] = b->org[j] +
					  b->scale * v[8 * ix[t + n] + j];
		for (int j = 0; j < 3; ++j) {
			e1[j] = p[1][j] - p[0][j];
			e2[j] = p[2][j] - p[0][j];
			o[j] = a[j] - p[0][j];
		}
		q[0] = d[1] * e2[2] - d[2] * e2[1];
		q[1] = d[2] * e2[0] - d[0] * e2[2];
		q[2] = d[0] * e2[1] - d[1] * e2[0];
		det = e1[0] * q[0] + e1[1] * q[1] + e1[2] * q[2];
		if (fabsf(det) < 1e-9f)
			continue;
		u = (o[0] * q[0] + o[1] * q[1] + o[2] * q[2]) / det;
		if (u < 0.0f || u > 1.0f)
			continue;
		r[0] = o[1] * e1[2] - o[2] * e1[1];
		r[1] = o[2] * e1[0] - o[0] * e1[2];
		r[2] = o[0] * e1[1] - o[1] * e1[0];
		w = (d[0] * r[0] + d[1] * r[1] + d[2] * r[2]) / det;
		if (w < 0.0f || u + w > 1.0f)
			continue;
		k = (e2[0] * r[0] + e2[1] * r[1] + e2[2] * r[2]) / det;
		if (k >= 0.0f && k < *hit)
			*hit = k;
	}
}

/*
 * How far from a to b the zone's solid surfaces let a line go, from 0
 * to 1: the near models of the cells whose boxes it passes through
 */
static float ray(const float a[3], const float b[3])
{
	float d[3], lo[3], hi[3], hit = 1.0f;

	for (int j = 0; j < 3; ++j) {
		d[j] = b[j] - a[j];
		lo[j] = fminf(a[j], b[j]);
		hi[j] = fmaxf(a[j], b[j]);
	}
	for (u32 i = 0; i < g_head->ncell; ++i) {
		const struct pack_cell *c = &g_cells[i];

		if (hi[0] < c->lo[0] || lo[0] > c->hi[0] || hi[1] < c->lo[1] ||
		    lo[1] > c->hi[1] || hi[2] < c->lo[2] || lo[2] > c->hi[2] ||
		    state_of(&g_geo[i]) != GEO_IN)
			continue;
		for (u32 k = 0; k < c->near_count; ++k) {
			const struct pack_batch *b =
				&g_batches[c->near_first + k];

			if (!(b->flags & B_BLEND))
				batch_ray(b, cell_base(i), a, d, &hit);
		}
	}
	return hit;
}

/*
 * A closed door that x, y, z steps into. The mesh has the doorway open,
 * so the door's place stands in for it. Steps away from it are let.
 */
static int shut_door(float x, float y, float z)
{
	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		float dx = e->pos[0] - x, dz = e->pos[2] - z;
		float mx = e->pos[0] - g_me[0], mz = e->pos[2] - g_me[2];
		float d = dx * dx + dz * dz;

		if (e->seen && e->kind == XI_OTHER &&
		    e->status == DOOR_CLOSED && fabsf(e->pos[1] - y) < 3.0f &&
		    d < DOOR_WIDTH * DOOR_WIDTH && d < mx * mx + mz * mz)
			return 1;
	}
	return 0;
}

/* a door (an entity of XI_OTHER's, named so) within reach of x, z */
static int near_door(float x, float z)
{
	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		float dx = e->pos[0] - x, dz = e->pos[2] - z;

		if (e->seen && e->kind == XI_OTHER &&
		    dx * dx + dz * dz < DOOR_REACH * DOOR_REACH)
			return 1;
	}
	return 0;
}

/*
 * The camera behind our character, looking the way it faces. The
 * facing is (cos h, -sin h) in x, z, the camera's (sin yaw, cos yaw).
 */
static void camera_at(const float *at)
{
	float f[3];

	g_yaw = atan2f(cosf(g_me_yaw), -sinf(g_me_yaw));
	g_pitch = -0.3f;
	forward(f);
	for (int i = 0; i < 3; ++i)
		g_pos[i] = at[i] - follow() * f[i];
	g_pos[1] += CHEST * g_up;
}

/* the camera to our character, once the server has said where it is */
static void to_self(void)
{
	u16 i = g_zone.self_index;
	float at[3];

	if (!g_zone.logged_in || i >= XI_ENTITIES)
		return;
	at[0] = g_zone.pos[0];
	at[1] = ground(g_zone.pos[0], g_zone.pos[1], g_zone.pos[2]);
	at[2] = g_zone.pos[2];
	camera_at(at);
}

/*
 * The connection lost (a sign-in that failed, or a server gone quiet):
 * why, and a box asking to sign in again (A), stay offline (B) or go
 * back to the sign-in menu (X). A sign-in again that fails tries again
 * every RETRY_MS, RETRIES times, as the server may still hold the last
 * session for a while.
 */
#define RETRY_MS 10000
#define RETRIES 6
static int g_lost;
static char g_lost_why[160];
static u64 g_retry_at; /* the next try by itself, 0 none */
static int g_retries;
static int g_signing; /* a sign-in asked for, made once the box says so */

static void lost(const char *why)
{
	g_lost = 1;
	snprintf(g_lost_why, sizeof(g_lost_why), "%.159s", why);
	log_line("disconnected: %s\n", why);
	log_counts(&g_zone);
}

/* the sockets and the zone's code, once; then a sign-in */
/* the profiles (session.h), and the one signed in with */
static struct net_profile g_profiles[NET_PROFILES];
static int g_nprofiles, g_profile;
/* the top screen's, for what is drawn outside the frame's loop */
static C3D_RenderTarget *g_top;

/* the socket and PS services are up */
static int g_soc_up;

/* sockets and compress.dat, once: 0 when they will not start */
static int net_ready(void)
{
	static u32 *soc;
	static int ready;

	if (ready)
		return 1;
	if (R_FAILED(psInit())) {
		lost("no PS service");
		return 0;
	}
	soc = memalign(0x1000, 0x100000);
	if (!soc || R_FAILED(socInit(soc, 0x100000))) {
		lost("no network (sockets or compress.dat)");
		return 0;
	}
	g_soc_up = 1;
	if (!net_huffman(&g_huffman)) {
		lost("no network (sockets or compress.dat)");
		return 0;
	}
	ready = 1;
	return 1;
}

/* Unity chat as we want it, on unless turned off (the client's 0xB2) */
static int g_unity_chat = 1;

static int profile_sign_in(struct net_profile *p, int which, char *err,
			   size_t errn);

static void hotbar_enter(void);

/* signs in again with the profile and character last used */
static int net_start(void)
{
	char err[300];

	if (!g_nprofiles)
		g_nprofiles = net_profiles(g_profiles, NET_PROFILES);
	printf("signing in...\n");
	if (!profile_sign_in(&g_profiles[g_profile], g_profile, err,
			     sizeof(err)) ||
	    !net_enter(&g_login, &g_zone, &g_huffman,
		       g_profiles[g_profile].character, err, sizeof(err))) {
		printf("network: %s\n", err);
		lost(err);
		return 0;
	}
	g_zone.unity_chat_on = (u8)g_unity_chat;
	hotbar_enter();
	printf("in the zone server's hands\n");
	return 1;
}

/*
 * The zone's pack, sdmc:/3ds/xinet/zones/z<zone>.xz3 (tools/zone3ds.py),
 * read when the server puts us in a zone. The pack the viewer started
 * with stays for the first zone when there is none for it. In the Mog
 * House, its room's pack, mh<room>.xz3 (tools/zonedump3ds.py), with the
 * town's collision, sky and flocks left as they are: the room is walked
 * on flat ground.
 */
/*
 * The zone lines (tools/lines3ds.py's lines.bin): walking into one asks
 * the server to go through it, once until we are out of them all
 */
struct zone_line {
	char name[4];
	float at[3], turn, half[3];
};

static u8 *g_lines_bin;
static const struct zone_line *g_zlines; /* this zone's */
static u32 g_nzlines;
static int g_in_line;
/*
 * The zone's sub-maps (lines3ds.py's submaps.bin, as lines.bin with the
 * number where a line's name is): the one we are in goes to the server
 * as it changes (0x0F2), as a transport boards those in its own
 */
static u8 *g_submaps_bin;
static const struct zone_line *g_submaps;
static u32 g_nsubmaps;
static int g_submap = -1;

/* a table of boxes by zone (lines.bin, submaps.bin), or NULL */
static u8 *load_boxes(const char *path, const char *magic)
{
	FILE *f = fopen(path, "rb");
	long size;
	u8 *bin;

	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	rewind(f);
	bin = size > 12 ? malloc(size) : NULL;
	if (bin &&
	    (fread(bin, 1, size, f) != (size_t)size || memcmp(bin, magic, 8))) {
		free(bin);
		bin = NULL;
	}
	fclose(f);
	return bin;
}

static void load_lines(void)
{
	g_lines_bin = load_boxes(DATA_FILE("zones/lines.bin"), "XL3L0001");
	g_submaps_bin = load_boxes(DATA_FILE("zones/submaps.bin"), "XS3B0001");
}

/* a zone's boxes in a table of them, and how many */
static const struct zone_line *boxes_for(const u8 *bin, u16 zone, u32 *count)
{
	u32 n, *index;

	*count = 0;
	if (!bin)
		return NULL;
	memcpy(&n, bin + 8, 4);
	index = (u32 *)(bin + 12);
	for (u32 i = 0; i < n; ++i)
		if (index[3 * i] == zone) {
			*count = index[3 * i + 2];
			return (const struct zone_line *)(index + 3 * n) +
			       index[3 * i + 1];
		}
	return NULL;
}

static void lines_for(u16 zone)
{
	g_zlines = boxes_for(g_lines_bin, zone, &g_nzlines);
	g_submaps = boxes_for(g_submaps_bin, zone, &g_nsubmaps);
	g_submap = -1;
}

/* whether we stand in a box */
static int in_box(const struct zone_line *l)
{
	float dx = g_me[0] - l->at[0], dz = g_me[2] - l->at[2];
	float c = cosf(l->turn), s = sinf(l->turn);

	return fabsf(dx * c - dz * s) <= l->half[0] &&
	       fabsf(g_me[1] - l->at[1]) <= l->half[1] &&
	       fabsf(dx * s + dz * c) <= l->half[2];
}

/* the sub-map we stand in, said to the server as it changes */
static void check_submap(void)
{
	int now = 0;
	u16 number;

	for (u32 i = 0; i < g_nsubmaps && !now; ++i)
		if (in_box(&g_submaps[i])) {
			memcpy(&number, g_submaps[i].name, 2);
			now = number;
		}
	if (now == g_submap)
		return;
	g_submap = now;
	xi_zone_submap(&g_zone, (u16)now);
	log_line("sub-map %d\n", now);
}

/*
 * An event moves our character about, some onto a zone line, and the PC
 * client crosses none of them. One we are left in stays uncrossed.
 */
static void check_lines(void)
{
	int in = 0;

	for (u32 i = 0; i < g_nzlines && !in; ++i) {
		const struct zone_line *l = &g_zlines[i];

		in = in_box(l);
		if (in && !g_in_line && ev_state() == EV_OFF) {
			xi_zone_line(&g_zone, l->name);
			log_line("zone line %.4s\n", l->name);
		}
	}
	g_in_line = in;
}

static void load_npc_names(u16 zone);

/* the pages' backdrop, behind them over the world */
#define BACKDROP 0x18203CFFu

/* the zone's name, in the top screen's picture */
static void loading_picture(u16 zone)
{
	const char *name = map_zone_name(zone);

	ui_fill(0, 0, UI_TOP_W, UI_H, BACKDROP);
	if (name && strcmp(name, "?"))
		ui_print((UI_TOP_W - ui_print_width(name)) / 2, 100, name,
			 UI_GOLD);
	ui_print_small((UI_TOP_W - ui_small_width("Loading...")) / 2, 124,
		       "Loading...", UI_GREY);
}

/*
 * Signed in, or trying again, with no zone read: what is drawn is the
 * map the viewer started with, which is not where we are.
 */
static int entering(void)
{
	return g_pack_zone < 0 && (g_net || g_lost);
}

/* the zone the lobby says our character is in, 0 when it does not */
static u16 lobby_zone(void)
{
	for (int i = 0; i < g_login.ncharacters; ++i)
		if (g_login.characters[i].id == g_login.character)
			return g_login.characters[i].zone;
	return 0;
}

/*
 * The zone's name over the top screen while its pack loads. Drawing it
 * waits for the GPU to finish the last frame, which draws the old pack
 * and the old zone's characters.
 */
static void loading_screen(u16 zone)
{
	if (g_ui && g_top) {
		ui_screen(UI_TOP);
		ui_clear();
		loading_picture(zone);
		ui_screen(UI_BOTTOM);
	}
	C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
	if (g_ui && g_top) {
		C3D_RenderTargetClear(g_top, C3D_CLEAR_ALL, 0x000000FF, 0);
		ui_render_top(g_top);
	}
	C3D_FrameEnd(0);
}

/*
 * The Mog House room's door (tools/lines3ds.py's mhdoors.bin), an entity
 * of ours at MH_DOOR to target, as the server sends none: A on it opens
 * the door's page (door_open). A zone change clears it.
 */
#define MH_DOOR (XI_ENTITIES - 1)

static void mog_door(u16 room)
{
	FILE *f = fopen(DATA_FILE("zones/mhdoors.bin"), "rb");
	struct xi_entity *e = &g_zone.entity[MH_DOOR];
	u8 head[12], d[20];
	u32 n = 0;
	u16 at;

	if (!f)
		return;
	if (fread(head, sizeof(head), 1, f) == 1 &&
	    !memcmp(head, "XD3M0001", 8))
		memcpy(&n, head + 8, 4);
	while (n-- && fread(d, sizeof(d), 1, f) == 1) {
		memcpy(&at, d, 2);
		if (at != room)
			continue;
		memset(e, 0, sizeof(*e));
		e->seen = 1;
		e->kind = XI_OTHER;
		memcpy(e->pos, d + 4, sizeof(e->pos));
		memcpy(&e->yaw, d + 16, sizeof(e->yaw));
		snprintf(e->name, sizeof(e->name), "Back to Town");
		break;
	}
	fclose(f);
}

/* the number the next file opened gets: it grows with files held open */
static int next_file(void)
{
	FILE *f = fopen("sdmc:/3ds/xinet/profiles.txt", "rb");
	int n = f ? fileno(f) : -1;

	if (f)
		fclose(f);
	return n;
}

static void zone_pack(u16 zone, u16 room)
{
	char path[64];
	FILE *f;

	io_idle_rest();
	g_pack_tries = 0;
	g_pack_again = 0;
	/* out of the Mog House, the town's pack still read */
	if (!room && !g_room_in && g_pack_zone == zone) {
		g_pack_room = 0;
		return;
	}
	/* the zone's own, also when we sign in inside its Mog House */
	if (zone != g_pack_zone) {
		lines_for(zone);
		load_npc_names(zone);
		log_line("zone %u: file %d next\n", zone, next_file());
		g_gmap_pick = -1;
		g_gmap_zone = -1;
		g_gmap_follow = 1;
		g_gmap_list = 0;
		log_line("zone %u: %s, %lu KB heap free\n", zone,
			 ev_zone(zone) ? "events" : "no events",
			 heap_free_kb());
	}
	g_pack_room = room;
	if (room) {
		data_path(path, sizeof(path), "zones/mh%u.xz3", room);
		f = io_fopen(path, "rb");
		if (f)
			fclose(f);
		else
			log_line("mog house room %u: no pack\n", room);
		/* no pack: the town's, read once, is not drawn */
		if (!f && !g_room_in && g_pack_zone == zone)
			return;
		if (f) {
			loading_screen(zone);
			gear_clear();
			shadows_clear();
			furn_free();
			ships_free();
			memset(g_player, 0, sizeof(g_player));
			memset(g_ridden, 0, sizeof(g_ridden));
			memset(g_rod, 0, sizeof(g_rod));
			g_room_in = load_pack(path) ? room : 0;
			log_line("mog house room %u: %s\n", room,
				 g_room_in ? "read" : "not read");
		}
		if (g_room_in) {
			read_near(g_zone.pos[0], g_zone.pos[2]);
			data_path(path, sizeof(path), "zones/mh%u.col", room);
			log_line("mog house room %u: %s\n", room,
				 col_file(path, g_up) ? "collision" :
							"no collision");
			mog_door(room);
			log_line("mog house room %u: exits %u, upstairs %u\n",
				 room, g_zone.mog_exit, g_zone.mog_upstairs);
			g_pack_zone = zone;
			return;
		}
		/* the town's pack is gone, or never read: read, not drawn */
	}
	g_room_in = 0;
	data_path(path, sizeof(path), "zones/z%u.xz3", zone);
	f = io_fopen(path, "rb");
	if (f)
		fclose(f);
	if (!f && g_pack_zone < 0 && errno == ENOENT) {
		log_line("zone %u: no pack, the first map stays\n", zone);
		g_pack_zone = zone;
		return;
	}
	g_pack_zone = zone;
	g_event_area = 0;
	scenery(zone, path, 1);
}

/*
 * The zone's map, sky and weather in place of those read, and its
 * collision when ground is set.
 */
static void scenery(u16 zone, const char *path, int ground)
{
	char dome[64];

	/*
	 * the GPU done with the last frame, which draws the old pack and the
	 * old zone's characters: theirs are made again as they come
	 */
	loading_screen(zone);
	gear_clear();
	shadows_clear();
	furn_free();
	ships_free();
	memset(g_player, 0, sizeof(g_player));
	memset(g_ridden, 0, sizeof(g_ridden));
	memset(g_rod, 0, sizeof(g_rod));
	if (load_pack(path)) {
		read_near(g_zone.pos[0], g_zone.pos[2]);
		log_line("zone %u: pack, %lu KB heap free\n", zone,
			 heap_free_kb());
		if (ground)
			log_line("zone %u: %s, %lu KB heap free\n", zone,
				 col_zone(zone, g_up) ? "collision" :
							"no collision",
				 heap_free_kb());
		log_line("zone %u: %s, %lu KB heap free\n", zone,
			 sky_zone(zone) ? "sky" : "no sky", heap_free_kb());
		sky_images_zone(zone);
		data_path(dome, sizeof(dome), "zones/%u.dome", zone);
		if (dome_load(dome, GEO_RESERVE, fx_bury))
			log_line("zone %u: its own sky, %lu KB linear free\n",
				 zone,
				 (unsigned long)(linearSpaceFree() / 1024));
		if (load_flocks(zone))
			log_line("zone %u: %lu flocks\n", zone,
				 (unsigned long)g_nflocks);
		if (wx_load(&g_weather, zone))
			log_line("zone %u: %lu weather generators\n", zone,
				 (unsigned long)g_weather.ngens);
		g_glow_zone = zone;
		load_glows();
		log_line(
			"zone %u: %lu cells, %lu KB of %lu read near us, %lu KB linear, %lu KB heap free\n",
			zone, g_head->ncell, (unsigned long)(g_geo_bytes >> 10),
			(unsigned long)(g_head->geo_bytes >> 10),
			(unsigned long)(linearSpaceFree() / 1024),
			heap_free_kb());
	} else {
		FILE *f = fopen(path, "rb");
		int there = f || errno != ENOENT;

		log_line("zone %u: no pack (%s)\n", zone,
			 there ? "not read" : "not on the card");
		if (f)
			fclose(f);
		if (ground && there && g_pack_tries < PACK_TRIES)
			g_pack_again = osGetTime() + PACK_AGAIN_MS;
	}
}

/* the zone's pack asked for again, when the card refused it */
static void pack_again(void)
{
	char path[64];

	g_pack_again = 0;
	++g_pack_tries;
	data_path(path, sizeof(path), "zones/z%d.xz3", g_pack_zone);
	scenery((u16)g_pack_zone, path, 1);
	g_unsettled = 1;
}

/*
 * Names by number: the items' (tools/items3ds.py's items.bin), the
 * spells' and the abilities' (tools/skills3ds.py's). Each one's number
 * and where its name starts, by number, then the names.
 */
struct names {
	u8 *bin;
	u32 n;
};

static struct names g_item_names, g_spell_names, g_ability_names;
static struct names g_key_item_names, g_zone_names;

/*
 * A table of names read on the card when one is asked for, as few are:
 * the heap keeps none of it, but the last FAR_CACHED found
 */
#define FAR_CACHED 4
#define FAR_LONGEST 384
struct far_names {
	/* opened for each lookup: the 3DS allows few files open at once */
	char path[128];
	u32 n, next;
	struct {
		u16 id;
		u8 used;
		char s[FAR_LONGEST];
	} cache[FAR_CACHED];
};

/* the log's names for one of an item and for more, and descriptions */
static struct far_names g_item_one, g_item_many, g_item_descs;
static struct names g_spell_descs, g_ability_descs, g_title_names;
/* merits' and their categories' names and descriptions (skills3ds.py) */
static struct names g_merit_names, g_jp_names;
/* the battle messages, their words and status effects (messages3ds.py) */
static struct names g_messages, g_sysmes, g_words, g_statuses;

static void load_names(struct names *t, const char *path)
{
	FILE *f = fopen(path, "rb");
	long size;

	if (!f)
		return;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	rewind(f);
	t->bin = size > 12 ? malloc(size) : NULL;
	if (t->bin && (fread(t->bin, 1, size, f) != (size_t)size ||
		       memcmp(t->bin, "XI3I0001", 8))) {
		free(t->bin);
		t->bin = NULL;
	}
	fclose(f);
	if (t->bin)
		memcpy(&t->n, t->bin + 8, 4);
	if (size >= BIG_READ)
		log_line("%s: %ld KB of heap\n", path, size >> 10);
}

static void open_far_names(struct far_names *t, const char *path)
{
	u8 head[12];

	FILE *f = fopen(path, "rb");

	if (!f)
		return;
	if (fread(head, 1, 12, f) == 12 && !memcmp(head, "XI3I0001", 8)) {
		snprintf(t->path, sizeof(t->path), "%s", path);
		memcpy(&t->n, head + 8, 4);
	}
	fclose(f);
}

/* the index's entry k: its number and where its name starts */
static int far_entry(FILE *f, u32 k, u16 *number, u32 *at)
{
	u8 e[8];

	if (fseek(f, 12 + 8 * k, SEEK_SET) || fread(e, 1, 8, f) != 8)
		return 0;
	memcpy(number, e, 2);
	memcpy(at, e + 4, 4);
	return 1;
}

/* as name_in(), the name kept until FAR_CACHED more are asked for */
static const char *far_name(struct far_names *t, u16 id)
{
	u32 lo = 0, hi = t->n;
	FILE *f;
	char *s;

	for (int i = 0; i < FAR_CACHED; ++i)
		if (t->cache[i].used && t->cache[i].id == id)
			return t->cache[i].s;
	/* one not found is kept too, so it is not looked for each frame */
	strcpy(t->cache[t->next].s, "?");
	f = t->n ? fopen(t->path, "rb") : NULL;
	while (f && lo < hi) {
		u32 mid = (lo + hi) / 2, at;
		u16 number;
		size_t got;

		if (!far_entry(f, mid, &number, &at))
			break;
		if (number < id) {
			lo = mid + 1;
			continue;
		}
		if (number > id) {
			hi = mid;
			continue;
		}
		s = t->cache[t->next].s;
		if (fseek(f, 12 + 8 * t->n + at, SEEK_SET))
			break;
		got = fread(s, 1, FAR_LONGEST - 1, f);
		s[got] = 0;
		break;
	}
	if (f)
		fclose(f);
	t->cache[t->next].id = id;
	t->cache[t->next].used = 1;
	s = t->cache[t->next].s;
	t->next = (t->next + 1) % FAR_CACHED;
	return s;
}

static const char *name_in(const struct names *t, u16 id)
{
	u32 lo = 0, hi = t->n;

	while (t->bin && lo < hi) {
		u32 mid = (lo + hi) / 2, at;
		u16 number;

		memcpy(&number, t->bin + 12 + 8 * mid, 2);
		if (number == id) {
			memcpy(&at, t->bin + 12 + 8 * mid + 4, 4);
			return (const char *)t->bin + 12 + 8 * t->n + at;
		}
		if (number < id)
			lo = mid + 1;
		else
			hi = mid;
	}
	return "?";
}

/*
 * What each item is (tools/items3ds.py's equip.bin, by number): the
 * slots it fits (bit n slot n, 0 for an item that is not gear), races
 * (bit n race n, 0 any), level and jobs (bit n job n); in "XE3E0002"
 * every item, with its flags (Rare, Ex) and a weapon's skill after them
 */
static u8 *g_gear_bin;
static u32 g_ngear, g_gear_row;

static void load_gear(const char *path)
{
	FILE *f = fopen(path, "rb");
	long size;

	if (!f)
		return;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	rewind(f);
	g_gear_bin = size >= 12 ? malloc(size) : NULL;
	if (g_gear_bin && fread(g_gear_bin, 1, size, f) == (size_t)size)
		g_gear_row = !memcmp(g_gear_bin, "XE3E0002", 8) ? 16 :
			     !memcmp(g_gear_bin, "XE3E0001", 8) ? 12 :
								  0;
	if (g_gear_bin && !g_gear_row) {
		free(g_gear_bin);
		g_gear_bin = NULL;
	}
	fclose(f);
	if (g_gear_bin)
		memcpy(&g_ngear, g_gear_bin + 8, 4);
	if (g_gear_bin && 12 + (long)g_ngear * g_gear_row > size)
		g_ngear = 0;
}

static const u8 *gear_row(u16 id)
{
	u32 lo = 0, hi = g_ngear;

	while (g_gear_bin && lo < hi) {
		u32 mid = (lo + hi) / 2;
		const u8 *r = g_gear_bin + 12 + g_gear_row * mid;
		u16 number;

		memcpy(&number, r, 2);
		if (number == id)
			return r;
		if (number < id)
			lo = mid + 1;
		else
			hi = mid;
	}
	return NULL;
}

/* the slots an item fits, 0 for one that is not gear */
static u16 gear_slots(u16 id, u16 *races, u16 *level, u32 *jobs)
{
	const u8 *r = gear_row(id);
	u16 slots;

	if (!r)
		return 0;
	memcpy(&slots, r + 2, 2);
	memcpy(races, r + 4, 2);
	memcpy(level, r + 6, 2);
	memcpy(jobs, r + 8, 4);
	return slots;
}

/* an item's flags (0x8000 Rare, 0x4000 Ex) and a weapon's skill; 0 none */
static u16 item_flags(u16 id, u8 *skill)
{
	const u8 *r = g_gear_row == 16 ? gear_row(id) : NULL;
	u16 flags = 0;

	*skill = 0;
	if (r) {
		memcpy(&flags, r + 12, 2);
		*skill = r[14];
	}
	return flags;
}

/*
 * whether the item fits the equipment slot: the game lists what fits,
 * whatever our job, level or race, and the server refuses the rest
 */
static int fits_slot(u16 id, int slot)
{
	u16 races, level;
	u32 jobs;

	return gear_slots(id, &races, &level, &jobs) >> slot & 1;
}

/* whether we can wear the item in the equipment slot, as we are */
static int we_can_wear(u16 id, int slot)
{
	const struct xi_stats *s = &g_zone.stats;
	u8 race = g_zone.self_index < XI_ENTITIES ?
			  g_zone.entity[g_zone.self_index].race :
			  0;
	u16 races, level;
	u32 jobs;
	u16 slots = gear_slots(id, &races, &level, &jobs);

	return (slots >> slot & 1) && (jobs >> s->job & 1) &&
	       level <= s->level && (!races || (races >> race & 1));
}

static const char *map_zone_name(u16 zone)
{
	return name_in(&g_zone_names, zone);
}

const char *item_name(u16 id)
{
	return name_in(&g_item_names, id);
}

/*
 * What was done (0x028) and said (0x017), on the Main tab's rows 5 to 16: an
 * attack plays the actor's attack motion, a hit the target's
 */
#define DONE_LINES 12
#define LOG_ROW 5
static char g_done[DONE_LINES][41];
static u32 g_ndone, g_actions_seen;

/*
 * Each log's lines whole, for the pages that wrap them to their width
 * (ui.pak): the Main tab's log, then the Chat, Party and LS tabs'
 */
#define HIST 40
#define LOG_COLOUR 0xE8E8F0FFu
/*
 * The compact log's marks on a line (compact_line): an icon before it,
 * the line a later one with the same key takes the place of (a spell's
 * start, its end), and how many times the same line came in a row
 */
enum { LOG_NONE, LOG_ELEMENT, LOG_ITEM, LOG_STATUS, LOG_BADGE };
/* LOG_BADGE's: g_badge's letters and colours */
enum {
	BADGE_ATTACK = 1,
	BADGE_MISS,
	BADGE_CRIT,
	BADGE_JA,
	BADGE_WS,
	BADGE_KO,
	BADGE_XP,
	BADGE_SKILL,
	BADGE_RANGED,
};
struct log_mark {
	u8 icon;
	u16 id;
	u32 key;
};
static struct {
	char text[160];
	u32 colour;
	struct log_mark mark;
	u16 count;
} g_hist[4][HIST];
static u32 g_nhist[4];
static int g_tab_dirty; /* a tab's page to be made again */
static u32 g_bags_shown; /* the bag changes the Items page shows */
/* the next Main log line's mark, taken by hist_add */
static struct log_mark g_mark;
/* lines back a key's line is looked for, to take its place */
#define KEY_REACH 8

/*
 * an action's second result on: a line of its own, not the one its
 * first result took over (its "casting..." line)
 */
static int g_later_line;

static void hist_add(int which, const char *line, u32 colour)
{
	struct log_mark mark = which ? (struct log_mark){ 0 } : g_mark;
	u32 n = g_nhist[which], k;

	if (g_later_line)
		mark.key = 0;
	if (!which)
		memset(&g_mark, 0, sizeof(g_mark));
	g_tab_dirty = 1;
	for (u32 back = 0; mark.key && back < KEY_REACH && back < n; ++back) {
		k = (n - 1 - back) % HIST;
		if (g_hist[which][k].mark.key != mark.key)
			continue;
		snprintf(g_hist[which][k].text, sizeof(g_hist[which][k].text),
			 "%s", line);
		g_hist[which][k].colour = colour;
		g_hist[which][k].mark = mark;
		return;
	}
	k = (n - 1) % HIST;
	if (n && !strcmp(g_hist[which][k].text, line) &&
	    g_hist[which][k].mark.icon == mark.icon) {
		++g_hist[which][k].count;
		return;
	}
	k = g_nhist[which]++ % HIST;
	snprintf(g_hist[which][k].text, sizeof(g_hist[which][k].text), "%s",
		 line);
	g_hist[which][k].colour = colour;
	g_hist[which][k].mark = mark;
	g_hist[which][k].count = 1;
}
static u32 g_foe; /* the last we hit or were hit by */

/*
 * The zone's NPCs' names (tools/events3ds.py's <zone>.npc), for those
 * the server has not named yet: 32 bytes each, the name then the id
 */
#define NPC_RECORD 32
static u8 *g_npc_names;
static u32 g_nnpc_names;

static void load_npc_names(u16 zone)
{
	char path[64];
	FILE *f;
	long size;

	free(g_npc_names);
	g_npc_names = NULL;
	g_nnpc_names = 0;
	data_path(path, sizeof(path), "zones/%u.npc", zone);
	f = io_fopen(path, "rb");
	if (!f) {
		log_line("%s: not opened, error %d\n", path, errno);
		return;
	}
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	fseek(f, 0, SEEK_SET);
	g_npc_names = size > 0 ? malloc(size) : NULL;
	if (g_npc_names && fread(g_npc_names, size, 1, f) == 1)
		g_nnpc_names = size / NPC_RECORD;
	fclose(f);
}

static const char *npc_name(u32 id)
{
	/* the list is in the order of the zone's indices, which ids end in */
	u32 at = id & 0xFFF;

	if (at < g_nnpc_names) {
		u8 *r = g_npc_names + at * NPC_RECORD;

		if ((r[28] | r[29] << 8 | r[30] << 16 | (u32)r[31] << 24) ==
		    id) {
			r[27] = 0;
			return (const char *)r;
		}
	}
	for (u32 k = 0; k < g_nnpc_names; ++k) {
		u8 *r = g_npc_names + k * NPC_RECORD;

		if ((r[28] | r[29] << 8 | r[30] << 16 | (u32)r[31] << 24) ==
		    id) {
			r[27] = 0;
			return (const char *)r;
		}
	}
	return NULL;
}

static const char *name_of(u32 id)
{
	const char *name = event_name(id);

	if (name)
		return name;
	for (int i = 0; id == g_login.character && i < g_login.ncharacters; ++i)
		if (g_login.characters[i].id == id &&
		    g_login.characters[i].name[0])
			return g_login.characters[i].name;
	/*
	 * an NPC's or a monster's from the zone's list first, as the game
	 * names them (the server's have underscores: "Field_Manual")
	 */
	name = npc_name(id);
	if (name && name[0])
		return name;
	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];

		if (e->seen && e->id == id && e->name[0])
			return e->name;
	}
	return "someone";
}

/* an entity's name: a player's from the server, else as name_of() */
static const char *shown_name(const struct xi_entity *e)
{
	const char *name = e->is_player ? e->name : npc_name(e->id);

	if (!name || !name[0])
		name = e->name;
	if (event_name(e->id))
		name = event_name(e->id);
	return name[0] ? name : "Target";
}

static void show_done(void)
{
	g_tab_dirty = 1;
	if (!console_shows(TAB_MAIN))
		return;
	on_tab(TAB_MAIN);
	for (u32 k = 0; k < DONE_LINES; ++k) {
		u32 n = g_ndone > DONE_LINES ? g_ndone - DONE_LINES + k : k;

		printf("\x1b[%lu;0H%s\x1b[K\n", LOG_ROW + k,
		       n < g_ndone ? g_done[n % DONE_LINES] : "");
	}
	on_tab(TAB_DEBUG);
}

static void say_done(const char *line)
{
	/* a line of the 40 columns the screen has */
	snprintf(g_done[g_ndone++ % DONE_LINES], sizeof(g_done[0]), "%.40s",
		 line);
	show_done();
}

/*
 * A line on the Main tab's log: on the console on as many lines of its
 * 40 columns as it takes, and whole for its page; not if its channel
 * (logchan.h) is hidden
 */
static void say_coloured(const char *line, u32 colour)
{
	size_t n = strlen(line);

	if (!logchan_shown(logchan_now()))
		return;
	hist_add(0, line, colour);
	for (size_t at = 0; at < n; at += 40)
		say_done(line + at);
}

static void say_long(const char *line)
{
	prog_chat(line);
	say_coloured(line, LOG_COLOUR);
}

/* monsters this near can be targeted */
#define TARGET_REACH 30.0f

static int targetable(int i)
{
	const struct xi_entity *e = &g_zone.entity[i];

	/* alive and shown, and not us: a monster, an NPC or another player */
	return e->seen && !e->hidden && i != g_zone.self_index &&
	       (e->is_player || e->kind != XI_NONE) && e->status != 2 &&
	       e->status != 3;
}

static int monster(int i)
{
	return i >= 0 && g_zone.entity[i].monster;
}

static float distance_to(int i)
{
	const float *p = g_zone.entity[i].pos;
	float dx = p[0] - g_me[0], dz = p[2] - g_me[2];

	return sqrtf(dx * dx + dz * dz);
}

/*
 * How far the nearest monster or NPC with a body is that has none drawn,
 * for the log: 0 when every one has
 */
static float nearest_unshown(void)
{
	float best = 0.0f;

	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		float d;

		if (!e->seen || (e->kind != 2 && e->kind != 3) ||
		    !gear_model_shown(e->model) || gear_shown(e->id))
			continue;
		d = distance_to(i);
		if (!best || d < best)
			best = d;
	}
	return best;
}

/* 1 when entity i is within about 60 degrees of where the camera looks */
static int ahead(int i)
{
	const float *p = g_zone.entity[i].pos;
	float dx = p[0] - g_me[0], dz = p[2] - g_me[2];
	float d = sqrtf(dx * dx + dz * dz);

	return d < 1.0f || (dx * sinf(g_yaw) + dz * cosf(g_yaw)) > 0.5f * d;
}

/*
 * The next monster to target, by distance: dir 1 the nearest farther
 * than the target, -1 the farthest nearer, going round at either end.
 * The party is left out, as the D-pad's up and down reach it. With no
 * target, the nearest ahead of the camera comes first.
 */
static void step_target(int dir)
{
	float now = g_target >= 0 ? distance_to(g_target) : -1.0f;
	float best = 0.0f, end = 0.0f, front = 0.0f;
	int pick = -1, first = -1, seen = -1;

	for (int i = 0; i < XI_ENTITIES; ++i) {
		float d;

		if (i == g_target || !targetable(i) || in_party(i))
			continue;
		d = distance_to(i);
		if (d > TARGET_REACH)
			continue;
		if (g_target < 0 && ahead(i) && (seen < 0 || d < front)) {
			front = d;
			seen = i;
		}
		/* the end it starts again from: the nearest, or the farthest */
		if (first < 0 || (dir > 0 ? d < end : d > end)) {
			end = d;
			first = i;
		}
		if ((dir > 0 ? d >= now : d <= now) &&
		    (pick < 0 || (dir > 0 ? d < best : d > best))) {
			best = d;
			pick = i;
		}
	}
	if (g_target < 0 || pick < 0)
		pick = seen >= 0 ? seen : first;
	if (pick >= 0)
		g_target = pick;
}

/*
 * Us and our party (0x0DD, trusts too) in turn, as the D-pad's up and
 * down go through them: dir 1 down the list, -1 up it
 */
static void step_party(int dir)
{
	int list[XI_MEMBERS + 1], n = 0, at = -1;

	if (g_zone.self_index < XI_ENTITIES)
		list[n++] = g_zone.self_index;
	for (int i = 0; i < g_zone.nmembers; ++i) {
		const struct xi_member *p = &g_zone.member[i];

		if (p->id != g_login.character && p->index < XI_ENTITIES &&
		    p->zone == g_zone.zone && g_zone.entity[p->index].seen &&
		    g_zone.entity[p->index].id == p->id)
			list[n++] = p->index;
	}
	if (!n)
		return;
	for (int k = 0; k < n; ++k)
		if (list[k] == g_target)
			at = k;
	at = at < 0 ? 0 : (at + dir + n) % n;
	g_target = list[at];
}

static int we_are_dead(void)
{
	return g_zone.status == 2 || g_zone.status == 3;
}

/*
 * A ranged attack (0x01A 0x10) on monster i: the server answers with the
 * shot's start (category 12) and its result (2)
 */
static void shoot(int i)
{
	if (i < 0 || i >= XI_ENTITIES || !monster(i)) {
		say_long("Ranged attack: no monster targeted.");
		return;
	}
	xi_zone_act(&g_zone, g_zone.entity[i].id, (u16)i, XI_RANGED);
	log_line("ranged attack on %d\n", i);
}

/* the target attacked (0x01A), or let go of */
static void fight(int on)
{
	if (on && g_target < 0)
		step_target(1);
	if (on && g_target >= 0)
		xi_zone_act(&g_zone, g_zone.entity[g_target].id, (u16)g_target,
			    XI_ATTACK);
	else if (!on)
		xi_zone_act(&g_zone, g_login.character, g_zone.self_index,
			    XI_DISENGAGE);
	g_engaged = on && g_target >= 0;
	g_fought = g_engaged ? g_zone.entity[g_target].id : 0;
	log_line("%s %d\n", g_engaged ? "attack" : "disengage", g_target);
}

static void show_menu(void);

/*
 * A list's cursor moved by the D-pad, from the last row to the first
 * and back, or a page by L and R, with its top row kept so that the
 * cursor shows
 */
void list_move(u32 down, int n, int rows, int *at, int *top)
{
	if (n <= 0) {
		*at = *top = 0;
		return;
	}
	if (down & KEY_DUP)
		*at = *at > 0 ? *at - 1 : n - 1;
	if (down & KEY_DDOWN)
		*at = *at + 1 < n ? *at + 1 : 0;
	/* L and R a page up and down, stopping at the ends */
	if (down & KEY_L)
		*at = *at > rows ? *at - rows : 0;
	if (down & KEY_R)
		*at = *at + rows < n ? *at + rows : n - 1;
	if (*at >= n)
		*at = n - 1;
	if (*at < *top)
		*top = *at;
	if (*at >= *top + rows)
		*top = *at - rows + 1;
}

/*
 * A list on the bottom screen in the game's art (ui.c), with ui.pak: a
 * title and a word in its corner, a window of PAGE_ROWS rows with the
 * cursor's lit and the hand on it, a bar where more rows are than show,
 * and a line of what the buttons do. Each row is a left and a right text.
 */
#define ROW_H 22
#define LIST_X 8
#define LIST_Y 30
#define LIST_W 304
/* a failure or a warning, in lists and messages */
#define BAD_COLOUR 0xFF6E5AFFu
#define TEXT_X (LIST_X + 30)
#define LIT 0xFFD87038u
static int g_ui;

/*
 * Items' icons (tools/items3ds.py's item_icons.bin): its index of item
 * numbers is read at the start, an icon as its row shows. Those shown
 * are kept in one texture of ICON_CELLS cells, the least lately shown
 * giving its cell to the next. An icon is stored as the PICA200 tiles
 * its own texture would have (2 by 2 of 8 by 8), copied whole into the
 * cell's.
 */
#define ICON_PX 16
#define ICON_TEX 128
#define ICON_CELLS ((ICON_TEX / ICON_PX) * (ICON_TEX / ICON_PX))
#define ICON_BYTES (ICON_PX * ICON_PX * 2)
static C3D_Tex g_icon_tex;
static struct io_idle g_icon_file;
static u16 *g_icon_index;
static u32 g_nicons, g_icon_tick;
static u16 g_icon_item[ICON_CELLS];
static u32 g_icon_used[ICON_CELLS];

static void load_item_icons(const char *path)
{
	u8 head[16];
	u32 n, px;

	if (!io_idle_open(&g_icon_file, path) ||
	    io_idle_read(&g_icon_file, 0, head, 16) != 16 ||
	    memcmp(head, "XI3C0001", 8))
		goto fail;
	memcpy(&n, head + 8, 4);
	memcpy(&px, head + 12, 4);
	g_icon_index = malloc(4 * (size_t)n);
	/* read again for another data set, the texture stays */
	if (px != ICON_PX || !g_icon_index ||
	    io_idle_read(&g_icon_file, 16, g_icon_index, 4 * n) != 4 * n ||
	    (!g_icon_tex.data &&
	     !C3D_TexInit(&g_icon_tex, ICON_TEX, ICON_TEX, GPU_RGBA4)))
		goto fail;
	memset(g_icon_tex.data, 0, g_icon_tex.size);
	C3D_TexFlush(&g_icon_tex);
	C3D_TexSetFilter(&g_icon_tex, GPU_LINEAR, GPU_LINEAR);
	ui_texture("icons", &g_icon_tex, ICON_TEX, ICON_TEX);
	g_nicons = n;
	return;
fail:
	free(g_icon_index);
	g_icon_index = NULL;
	io_idle_shut(&g_icon_file);
}

/* where item's icon is in the file's icons, or -1 (index: 2 words each) */
static int icon_place(u16 item)
{
	u32 lo = 0, hi = g_nicons;

	while (lo < hi) {
		u32 mid = (lo + hi) / 2;
		u16 number = g_icon_index[2 * mid];

		if (number == item)
			return (int)mid;
		if (number < item)
			lo = mid + 1;
		else
			hi = mid;
	}
	return -1;
}

/* item's icon's cell, read into the texture if it is not there; or -1 */
static int icon_cell(u16 item)
{
	u8 icon[ICON_BYTES];
	int cell = 0, at;
	u32 cols = ICON_TEX / ICON_PX, x, ytop;

	if (!g_nicons || !item)
		return -1;
	for (int c = 0; c < ICON_CELLS; ++c) {
		if (g_icon_item[c] == item) {
			g_icon_used[c] = ++g_icon_tick;
			return c;
		}
		if (g_icon_used[c] < g_icon_used[cell])
			cell = c;
	}
	at = icon_place(item);
	if (at < 0 ||
	    io_idle_read(&g_icon_file, 16 + 4 * g_nicons + (u32)at * ICON_BYTES,
			 icon, ICON_BYTES) != ICON_BYTES)
		return -1;
	/* its four tiles into the cell's: rows of tiles count from below */
	x = (u32)cell % cols * ICON_PX;
	ytop = (u32)cell / cols * ICON_PX;
	for (u32 ty = 0; ty < ICON_PX / 8; ++ty)
		for (u32 tx = 0; tx < ICON_PX / 8; ++tx) {
			u32 row = ty + (ICON_TEX - ytop - ICON_PX) / 8;
			u32 col = tx + x / 8;

			memcpy((u8 *)g_icon_tex.data +
				       (row * (ICON_TEX / 8) + col) * 128,
			       icon + (ty * (ICON_PX / 8) + tx) * 128, 128);
		}
	C3D_TexFlush(&g_icon_tex);
	g_icon_item[cell] = item;
	g_icon_used[cell] = ++g_icon_tick;
	return cell;
}

static void job_icon(int job, float x, float y, float size);

/* item's icon, ICON_PX square, its top left at x, y */
static void item_icon(u16 item, float x, float y)
{
	int cell = icon_cell(item);
	float u, v;

	if (cell < 0)
		return;
	u = (float)(cell % (ICON_TEX / ICON_PX) * ICON_PX);
	v = (float)(cell / (ICON_TEX / ICON_PX) * ICON_PX);
	ui_image(x, y, x + ICON_PX, y + ICON_PX, "icons", u, v, u + ICON_PX,
		 v + ICON_PX);
}

/*
 * Jobs' icons (tools/macros3ds.py's jobicons.bin): one texture, a grid
 * of cells, cell n job n's and cell 0 the game's own
 */
static C3D_Tex g_job_tex;
static u32 g_job_cell, g_job_cols, g_job_cells;

static void load_job_icons(const char *path)
{
	size_t size = 0;
	u8 *f = read_all(path, &size, 0);
	u32 h[3];

	if (!f || size < 20 || memcmp(f, "XJ3I0001", 8))
		goto done;
	memcpy(h, f + 8, sizeof(h));
	if (!h[2] || 20 + (size_t)h[0] * h[1] * 2 > size ||
	    !C3D_TexInit(&g_job_tex, h[0], h[1], GPU_RGBA4))
		goto done;
	memcpy(g_job_tex.data, f + 20, (size_t)h[0] * h[1] * 2);
	C3D_TexFlush(&g_job_tex);
	/* pixel art: kept sharp */
	C3D_TexSetFilter(&g_job_tex, GPU_NEAREST, GPU_NEAREST);
	ui_texture("jobs", &g_job_tex, h[0], h[1]);
	g_job_cell = h[2];
	g_job_cols = h[0] / h[2];
	g_job_cells = g_job_cols * (h[1] / h[2]);
done:
	free(f);
}

static void job_icon(int job, float x, float y, float size)
{
	float u, v;

	if (!g_job_cell || job < 0 || (u32)job >= g_job_cells)
		return;
	u = (float)((u32)job % g_job_cols * g_job_cell);
	v = (float)((u32)job / g_job_cols * g_job_cell);
	ui_image(x, y, x + size, y + size, "jobs", u, v, u + g_job_cell,
		 v + g_job_cell);
}

/*
 * The sign-in pages take PlayOnline's look, as the PC's do before the
 * game starts: a deep blue, a lighter title bar, thin light frames, a
 * blue bar on the lit row and the keys on a bar of their own. Drawn with
 * our own fills: no PlayOnline file is read.
 */
static int g_pol;
#define POL_DEEP 0x0A1430FFu
#define POL_LOW 0x1C3468FFu
#define POL_BAR_TOP 0x5A82C8FFu
#define POL_BAR_LOW 0x24448CFFu
#define POL_LINE 0x8CB4ECFFu
#define POL_LIT 0x2C62C4FFu
#define POL_PALE 0xC8DCF8FFu
#define POL_BAR_H 26
#define POL_KEYS_Y 215

/* from top to bottom in bands, one colour to the other */
static void pol_gradient(float x0, float y0, float x1, float y1, u32 top,
			 u32 bottom)
{
	for (float y = y0; y < y1; y += 4) {
		float t = (y - y0) / (y1 - y0);
		u32 c = 0xFF;

		for (int shift = 8; shift < 32; shift += 8) {
			float a = (float)(top >> shift & 0xFF);
			float b = (float)(bottom >> shift & 0xFF);

			c |= (u32)(a + (b - a) * t) << shift;
		}
		ui_fill(x0, y, x1, fminf(y + 4, y1), c);
	}
}

static void pol_frame(float x, float y, float w, float h)
{
	ui_fill(x, y, x + w, y + 1, POL_LINE);
	ui_fill(x, y + h - 1, x + w, y + h, POL_LINE);
	ui_fill(x, y, x + 1, y + h, POL_LINE);
	ui_fill(x + w - 1, y, x + w, y + h, POL_LINE);
}

/*
 * The sign-in pages' own art (platforms/3ds/art.png, in the romfs): XI on
 * Anything's crystal and the XIFO emblem, at 64, 32 and 16 pixels.
 * tex3ds keeps the image's top at the texture's last row, so v runs up.
 */
#define ART "xiart"
#define ART_PX 128
static C3D_Tex g_art_tex;
static int g_art;

static void art_load(void)
{
	static int tried;
	Tex3DS_Texture t;
	FILE *f;

	if (tried)
		return;
	tried = 1;
	f = fopen("romfs:/art.t3x", "rb");
	if (!f)
		return;
	t = Tex3DS_TextureImportStdio(f, &g_art_tex, NULL, false);
	fclose(f);
	if (!t)
		return;
	Tex3DS_TextureFree(t);
	C3D_TexSetFilter(&g_art_tex, GPU_LINEAR, GPU_LINEAR);
	ui_texture(ART, &g_art_tex, ART_PX, ART_PX);
	g_art = 1;
}

/* the crystal (fo 0) or the emblem (fo 1), size 64, 32 or 16 */
static void art_draw(float x, float y, int size, int fo)
{
	float u = size == 64 ? fo * 64 : size == 32 ? fo * 32 : 64 + fo * 16;
	float v = size == 64 ? 0 : 64;

	if (g_art)
		ui_image(x, y, x + size, y + size, ART, u, ART_PX - v,
			 u + size, ART_PX - v - size);
}

/* the game's windows are mostly clear over the world: a backdrop here */
static void backdrop(const char *title, const char *corner)
{
	ui_screen(UI_BOTTOM);
	ui_clear();
	if (g_pol) {
		pol_gradient(0, 0, UI_W, UI_H, POL_DEEP, POL_LOW);
		pol_gradient(0, 0, UI_W, POL_BAR_H, POL_BAR_TOP, POL_BAR_LOW);
		ui_fill(0, POL_BAR_H, UI_W, POL_BAR_H + 1, POL_LINE);
		ui_fill(0, POL_KEYS_Y, UI_W, UI_H, 0x060C20FFu);
		ui_fill(0, POL_KEYS_Y, UI_W, POL_KEYS_Y + 1, POL_LINE);
		ui_print(12, 4, title, UI_WHITE);
		if (corner && corner[0])
			ui_print(UI_W - 12 - ui_print_width(corner), 4, corner,
				 POL_PALE);
		return;
	}
	ui_fill(0, 0, UI_W, UI_H, BACKDROP);
	ui_frame(0, 0, UI_W, UI_H, 1.0f, 0);
	ui_print(12, 8, title, UI_GOLD);
	if (corner && corner[0])
		ui_print(UI_W - 12 - ui_print_width(corner), 8, corner,
			 UI_WHITE);
}

/* s, cut short with ".." to fit w pixels */
/* s cut, with "..", to w pixels in the small letters */
static void fit_small(char *s, size_t size, float w)
{
	char t[64] = "..";
	size_t n = strlen(s);

	if (ui_small_width(s) <= w)
		return;
	while (n-- > 0) {
		snprintf(t, sizeof(t), "%.*s..", (int)n, s);
		if (ui_small_width(t) <= w)
			break;
	}
	snprintf(s, size, "%s", t);
}

static void fit(char *s, size_t size, float w)
{
	size_t n = strlen(s);

	if (ui_print_width(s) <= w)
		return;
	while (n > 0) {
		s[--n] = 0;
		if (n + 3 > size)
			continue;
		memcpy(s + n, "..", 3);
		if (ui_print_width(s) <= w)
			return;
		s[n] = 0;
	}
}

void page_list(const char *title, const char *corner, int n, int at, int top,
	       row_of row, const char *empty, const char *keys)
{
	float bar_h = PAGE_ROWS * ROW_H - 4;

	backdrop(title, corner);
	if (g_pol) {
		ui_fill(LIST_X, LIST_Y, LIST_X + LIST_W,
			LIST_Y + PAGE_ROWS * ROW_H + 8, 0x00000040u);
		pol_frame(LIST_X, LIST_Y, LIST_W, PAGE_ROWS * ROW_H + 8);
	} else {
		ui_frame(LIST_X, LIST_Y, LIST_W, PAGE_ROWS * ROW_H + 8, 1.0f,
			 1);
	}
	if (!n)
		ui_print(TEXT_X, LIST_Y + 7, empty, UI_GREY);
	for (int r = 0; r < PAGE_ROWS && top + r < n; ++r) {
		int k = top + r;
		float y = LIST_Y + 4 + r * ROW_H, rw, text_x;
		struct row w = { "", "", UI_WHITE, 0 };
		u32 c;

		row(k, &w);
		if (w.head) {
			float hw = ui_small_width(w.left);

			ui_print_small(LIST_X + 10, y + 6, w.left, POL_PALE);
			ui_fill(LIST_X + 16 + hw, y + ROW_H / 2,
				LIST_X + LIST_W - 18, y + ROW_H / 2 + 1,
				0x8CB4EC70u);
			continue;
		}
		c = k != at ? w.colour : g_pol ? UI_WHITE : UI_GOLD;
		fit(w.right, sizeof(w.right), LIST_W / 2);
		rw = ui_print_width(w.right);
		text_x = w.icon || w.crest || w.image || w.tag[0] || w.job ||
					 w.art ?
				 TEXT_X + ICON_PX + 4 :
				 TEXT_X;
		fit(w.left, sizeof(w.left), LIST_X + LIST_W - 24 - rw - text_x);
		if (k == at && g_pol) {
			ui_fill(LIST_X + 4, y, LIST_X + LIST_W - 14, y + ROW_H,
				POL_LIT);
			ui_fill(LIST_X + 4, y, LIST_X + LIST_W - 14, y + 1,
				POL_LINE);
		} else if (k == at) {
			ui_fill(LIST_X + 4, y, LIST_X + LIST_W - 14, y + ROW_H,
				LIT);
		}
		if (w.icon)
			item_icon(w.icon, TEXT_X, y + (ROW_H - ICON_PX) / 2);
		if (w.job)
			job_icon(w.job - 1, TEXT_X, y + (ROW_H - ICON_PX) / 2,
				 ICON_PX);
		if (w.image)
			ui_image(TEXT_X, y + (ROW_H - ICON_PX) / 2,
				 TEXT_X + ICON_PX, y + (ROW_H + ICON_PX) / 2,
				 w.image, 0, 0, 16, 16);
		if (w.art)
			art_draw(TEXT_X + (ICON_PX - 16) / 2,
				 y + (ROW_H - 16) / 2, 16, w.art - 1);
		if (w.tag[0]) {
			float ty = y + (ROW_H - ICON_PX) / 2;

			ui_fill(TEXT_X, ty, TEXT_X + ICON_PX, ty + ICON_PX,
				w.tag_colour);
			ui_print_small(
				TEXT_X + (ICON_PX - ui_small_width(w.tag)) / 2,
				ty + 1, w.tag, UI_WHITE);
		}
		if (w.crest) {
			float u = (w.crest - 1) % 8 * 32.0f;
			float v = (w.crest - 1) / 8 * 32.0f;

			ui_image(TEXT_X - 2, y + 1, TEXT_X + ICON_PX + 2,
				 y + 21, "crests", u, v, u + 32, v + 32);
		}
		ui_print(text_x, y + 3, w.left, c);
		ui_print(LIST_X + LIST_W - 18 - rw, y + 3, w.right, c);
		if (w.bar) {
			float x0 = text_x, x1 = LIST_X + LIST_W - 18;

			ui_fill(x0, y + ROW_H - 3, x1, y + ROW_H - 1,
				0x00000080u);
			ui_fill(x0, y + ROW_H - 3,
				x0 + (x1 - x0) * (w.bar - 1) / 100.0f,
				y + ROW_H - 1, 0x60C0E8FFu);
		}
		if (k == at)
			ui_hand(TEXT_X - 4, y, ROW_H);
	}
	if (n > PAGE_ROWS) {
		float x = LIST_X + LIST_W - 11, y = LIST_Y + 6;

		ui_fill(x, y, x + 4, y + bar_h, 0x00000060u);
		ui_fill(x, y + bar_h * top / n, x + 4,
			y + bar_h * (top + PAGE_ROWS) / n,
			g_pol ? POL_LINE : UI_GOLD);
	}
	ui_print(12, 218, keys_named(keys), g_pol ? POL_PALE : UI_GREY);
	ui_show(1);
}

/* the row of page_list's under a touch, or -1 */
static int page_row_at(int px, int py, int n, int top)
{
	int r = (py - (LIST_Y + 4)) / ROW_H;

	if (px < LIST_X || px >= LIST_X + LIST_W || py < LIST_Y + 4 ||
	    r >= PAGE_ROWS || top + r >= n)
		return -1;
	return top + r;
}

/*
 * A home point crystal's menu (HP_EVENT), on rows 21 to 28: setting our
 * home point, or going to another we have been to. Its numbers: 1 when
 * travel is on, then four words of bits, the home points we have been
 * to, then our gil, and last the crystal's own index (bits 0-15) and
 * 0x20000 when we hold Rhapsody in White.
 */
#define HP_ROWS 6
static int g_hp_page; /* 0 shut, 1 its first page, 2 where to go */
/*
 * a shop's page: 0 shut, SHOP_BUY or SHOP_SELL, or SHOP_MENUS for one of
 * menus.c's
 */
static int g_shop;
#define SHOP_BUY 1
#define SHOP_SELL 2
#define SHOP_MENUS 3
/* 1 while the shop is a guild's (0x086), whose lists are its own */
static int g_guild;
/* our bags' page: 0 shut, else 1 and the bag shown in g_bag */
static int g_bags;
/* the Moogle's or the door's page (MOG_TOP...): 0 shut */
static int g_mog;
static int g_hp_at, g_hp_top, g_hp_n;
static u8 g_hp_list[128];
static u32 g_events_seen;
/* an event's choices on the bottom screen (event.c), and its cursor */
static int g_ev_page, g_ev_at, g_ev_top;

static const char *const g_hp_first[] = { "Set as home point", "Travel",
					  "Leave" };

/*
 * A survival guide's page (SG_EVENT) shares the home point's: its travel
 * list only, by gil or by tabs
 */
static int g_sg;
/* its view, SELECT going on to the next: all, favourites, by region */
enum { SG_ALL, SG_FAVORITES, SG_REGIONS, SG_VIEWS };
static int g_sg_view;
/* the list's row whose fare is being chosen, or -1; the fare lit */
static int g_sg_pay = -1, g_sg_pay_at;

static u32 sg_gil(void)
{
	u32 p = (u32)g_zone.event.num[1];

	return p & 0x0400 ? 0 : p & 0x2000 ? 200 : 1000;
}

static u32 sg_tabs(void)
{
	u32 p = (u32)g_zone.event.num[1];

	return p & 0x0400 ? 0 : p & 0x2000 ? 10 : 50;
}

/* the fares to choose between: in gil, or in tabs */
static void sg_pay_row(int k, struct row *r)
{
	u32 tabs = (u32)g_zone.event.num[1] >> 16;
	int short_of = k ? tabs < sg_tabs() :
			   (u32)g_zone.event.num[2] < sg_gil();

	snprintf(r->left, sizeof(r->left), "%s",
		 k ? "Pay in tabs" : "Pay in gil");
	snprintf(r->right, sizeof(r->right), "%lu %s",
		 (unsigned long)(k ? sg_tabs() : sg_gil()), k ? "tabs" : "gil");
	if (short_of)
		r->colour = 0x9090A0FFu;
}

static void hp_row(int k, struct row *r)
{
	const struct xi_event *ev = &g_zone.event;
	int from = ev->num[7] & 0xffff, rhapsody = !!(ev->num[7] & 0x20000);

	if (g_sg) {
		const char *name = map_zone_name((u16)sg_zone(g_hp_list[k]));

		snprintf(r->left, sizeof(r->left), "%s%s",
			 sg_favorite(g_hp_list[k]) ? "* " : "",
			 name ? name : "?");
		if (g_sg_view == SG_REGIONS)
			snprintf(r->right, sizeof(r->right), "%s",
				 sg_region_name(sg_region(g_hp_list[k])));
		else
			snprintf(r->right, sizeof(r->right), "%lu gil",
				 (unsigned long)sg_gil());
		return;
	}
	if (g_hp_page == 1) {
		snprintf(r->left, sizeof(r->left), "%s", g_hp_first[k]);
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s", hp_name(g_hp_list[k]));
	snprintf(r->right, sizeof(r->right), "%u gil",
		 hp_cost(from, g_hp_list[k], rhapsody));
}

/* a page of ours closed: the tab's text back, if no other page shows */
static void page_closed(void)
{
	if (g_ui && !g_main && !g_menu && !g_hp_page && !g_ev_page && !g_shop &&
	    !g_bags && !g_mog)
		set_tab(g_tab);
}

static void show_hp(void)
{
	const struct xi_event *ev = &g_zone.event;
	const char *const *first = g_hp_first;
	int from = ev->num[7] & 0xffff, rhapsody = !!(ev->num[7] & 0x20000);
	char gil[24];

	if (g_ui && g_hp_page && g_sg) {
		static const char *const view[] = { "Survival Guide",
						    "Favorite Guides",
						    "Guides by Region" };
		char help[64];

		snprintf(gil, sizeof(gil), "%ld gil, %lu tabs",
			 (long)ev->num[2],
			 (unsigned long)((u32)ev->num[1] >> 16));
		if (g_sg_pay >= 0) {
			const char *name = map_zone_name(
				(u16)sg_zone(g_hp_list[g_sg_pay]));

			page_list(name ? name : "?", gil, 2, g_sg_pay_at, 0,
				  sg_pay_row, "", "A: go  B: back");
			return;
		}
		snprintf(help, sizeof(help),
			 "A: go  Y: %lu tabs  X: fav  SEL: view",
			 (unsigned long)sg_tabs());
		page_list(view[g_sg_view], gil, g_hp_n, g_hp_at, g_hp_top,
			  hp_row,
			  g_sg_view == SG_FAVORITES ? "X marks a favorite." :
						      "No other guides yet.",
			  help);
		return;
	}
	if (g_ui && g_hp_page) {
		snprintf(gil, sizeof(gil), "%ld gil", (long)ev->num[5]);
		page_list(g_hp_page == 1 ? "Home Point" : "Travel",
			  g_hp_page == 2 ? gil : "",
			  g_hp_page == 1 ? 3 : g_hp_n, g_hp_at, g_hp_top,
			  hp_row, "Nowhere else yet.",
			  g_hp_page == 1 ? "A: choose  B: leave" :
					   "A: go  B: back");
		return;
	}
	if (g_ui) {
		page_closed();
		return;
	}
	if (g_hp_page && g_tab != TAB_MAIN)
		set_tab(TAB_MAIN);

	on_tab(TAB_MAIN);
	printf("\x1b[20;0H");
	for (int r = 0; r < HP_ROWS + 2; ++r) {
		int k = g_hp_top + r;

		if (g_sg) {
			const char *name = k < g_hp_n ?
						   map_zone_name((u16)sg_zone(
							   g_hp_list[k])) :
						   NULL;

			if (r < HP_ROWS && k < g_hp_n)
				printf("%c %.26s", k == g_hp_at ? '>' : ' ',
				       name ? name : "?");
		} else if (g_hp_page == 1 && r < 3)
			printf("%c %s", r == g_hp_at ? '>' : ' ', first[r]);
		else if (g_hp_page == 2 && r < HP_ROWS && k < g_hp_n)
			printf("%c %.26s %u", k == g_hp_at ? '>' : ' ',
			       hp_name(g_hp_list[k]),
			       hp_cost(from, g_hp_list[k], rhapsody));
		else if (g_hp_page == 2 && r == HP_ROWS)
			printf("%ld gil. A: go, B: back", (long)ev->num[5]);
		else if (g_hp_page == 2 && !g_hp_n && !r)
			printf("  nowhere else yet");
		printf("\x1b[K\n");
	}
	on_tab(TAB_DEBUG);
}

/* the crystal answered, and its menu shut */
static void hp_reply(u32 option)
{
	if (option >> 16)
		xi_zone_event_reply(&g_zone, option, 1);
	xi_zone_event_reply(&g_zone, option, 0);
	log_line("home point option %08lx\n", option);
	g_hp_page = g_sg = 0;
	show_hp();
}

/*
 * A guide's answer, as survival_guide.lua takes it: 1 (travel), bit 8
 * to pay in tabs, the guide in bits 16 and up. Leaving cancels.
 */
static void sg_reply(u32 option)
{
	xi_zone_event_reply(&g_zone, option, 0);
	log_line("survival guide option %08lx\n", option);
	g_hp_page = g_sg = 0;
	g_sg_pay = -1;
	show_hp();
}

/* the guides we have been to, but this zone's, in the view's order */
static void sg_list(void)
{
	const struct xi_event *ev = &g_zone.event;

	g_hp_n = 0;
	for (int i = 0; i < sg_count() && g_hp_n < 128; ++i)
		if (sg_known(i, ev->num + 3) && sg_zone(i) != g_zone.zone &&
		    (g_sg_view != SG_FAVORITES || sg_favorite(i)))
			g_hp_list[g_hp_n++] = (u8)i;
	for (int i = 1; g_sg_view == SG_REGIONS && i < g_hp_n; ++i)
		for (int k = i; k > 0 && sg_region(g_hp_list[k - 1]) >
						 sg_region(g_hp_list[k]);
		     --k) {
			u8 t = g_hp_list[k];

			g_hp_list[k] = g_hp_list[k - 1];
			g_hp_list[k - 1] = t;
		}
	if (g_hp_at >= g_hp_n)
		g_hp_at = g_hp_n ? g_hp_n - 1 : 0;
	if (g_hp_top > g_hp_at)
		g_hp_top = g_hp_at;
}

static void sg_open(void)
{
	char path[64];

	snprintf(path, sizeof(path), NOTES_DIR "/%lu.sg",
		 (unsigned long)g_login.character);
	mkdir(NOTES_DIR, 0777);
	sg_favorites_load(path);
	g_hp_at = g_hp_top = 0;
	sg_list();
	g_sg = 1;
	g_sg_pay = -1;
	g_hp_page = 2;
	g_hp_at = g_hp_top = 0;
	show_hp();
}

/*
 * The fare page's buttons: A pays as lit, if there is enough, B goes back
 * to the list
 */
static void sg_pay_pad(u32 down)
{
	u32 tabs = (u32)g_zone.event.num[1] >> 16, guide;
	int top = 0;

	guide = (u32)g_hp_list[g_sg_pay] << 16;
	list_move(down, 2, PAGE_ROWS, &g_sg_pay_at, &top);
	if (down & KEY_A && !g_sg_pay_at &&
	    (u32)g_zone.event.num[2] >= sg_gil()) {
		sg_reply(1u | guide);
		return;
	}
	if (down & KEY_A && g_sg_pay_at && tabs >= sg_tabs()) {
		sg_reply(1u | 0x100u | guide);
		return;
	}
	if (down & KEY_B)
		g_sg_pay = -1;
	show_hp();
}

static void sg_pad(u32 down)
{
	u32 tabs = (u32)g_zone.event.num[1] >> 16;
	int gil_ok = (u32)g_zone.event.num[2] >= sg_gil();

	if (g_sg_pay >= 0) {
		sg_pay_pad(down);
		return;
	}
	list_move(down, g_hp_n, g_ui ? PAGE_ROWS : HP_ROWS, &g_hp_at,
		  &g_hp_top);
	/* a free trip, or no page to ask on, goes at once */
	if (down & KEY_A && g_hp_n && gil_ok && (!sg_gil() || !g_ui)) {
		sg_reply(1u | (u32)g_hp_list[g_hp_at] << 16);
		return;
	}
	if (down & KEY_A && g_hp_n && g_ui) {
		g_sg_pay = g_hp_at;
		g_sg_pay_at = !gil_ok && tabs >= sg_tabs();
		show_hp();
		return;
	}
	if (down & KEY_Y && g_hp_n && tabs >= sg_tabs()) {
		sg_reply(1u | 0x100u | (u32)g_hp_list[g_hp_at] << 16);
		return;
	}
	if (down & KEY_B) {
		sg_reply(0x40000000u);
		return;
	}
	if (down & KEY_X && g_hp_n) {
		sg_set_favorite(g_hp_list[g_hp_at],
				!sg_favorite(g_hp_list[g_hp_at]));
		sg_list();
	}
	if (down & KEY_SELECT) {
		g_sg_view = (g_sg_view + 1) % SG_VIEWS;
		g_hp_at = g_hp_top = 0;
		sg_list();
	}
	show_hp();
}

static void hp_pad(u32 down)
{
	const struct xi_event *ev = &g_zone.event;
	int n = g_hp_page == 1 ? 3 : g_hp_n;

	/* as main_pad: made again only for a button */
	if (!down)
		return;
	if (g_sg) {
		sg_pad(down);
		return;
	}
	list_move(down, n, g_ui ? PAGE_ROWS : HP_ROWS, &g_hp_at, &g_hp_top);
	if (down & KEY_A && g_hp_page == 1) {
		if (g_hp_at == 0) {
			hp_reply(1);
			return;
		}
		if (g_hp_at == 2) {
			hp_reply(0);
			return;
		}
		/* the places been to, this zone's too */
		g_hp_n = 0;
		for (int i = 0; ev->num[0] && i < hp_count() && i < 128; ++i)
			if ((ev->num[1 + i / 32] >> (i % 32)) & 1)
				g_hp_list[g_hp_n++] = (u8)i;
		g_hp_page = 2;
		g_hp_at = g_hp_top = 0;
	} else if (down & KEY_A && g_hp_page == 2 && g_hp_n) {
		hp_reply(2u | (u32)g_hp_list[g_hp_at] << 16);
		return;
	}
	if (down & KEY_B) {
		if (g_hp_page == 2) {
			g_hp_page = 1;
			g_hp_at = 1;
			g_hp_top = 0;
		} else {
			hp_reply(0);
			return;
		}
	}
	show_hp();
}

/* our own entity, or NULL */
static const struct xi_entity *me(void)
{
	return g_zone.self_index < XI_ENTITIES ?
		       &g_zone.entity[g_zone.self_index] :
		       NULL;
}

int ev_actor_busy(uint32_t who)
{
	return gear_busy(who);
}

int ev_actor_at(uint32_t who, float pos[3], float *yaw)
{
	if (who == g_zone.login->character) {
		memcpy(pos, g_me, sizeof(g_me));
		*yaw = g_me_yaw;
		return 1;
	}
	for (int i = 0; i < XI_ENTITIES; ++i) {
		if (!g_zone.entity[i].seen || g_zone.entity[i].id != who)
			continue;
		memcpy(pos, g_zone.entity[i].pos, 12);
		*yaw = g_zone.entity[i].yaw;
		/* a scene's mark holds over what the server says */
		for (int k = 0; k < g_nmarked; ++k) {
			if (g_marked[k].i != i)
				continue;
			memcpy(pos, g_marked[k].pos, 12);
			if (g_marked[k].turns)
				*yaw = g_marked[k].yaw;
		}
		return 1;
	}
	return 0;
}

/*
 * The party and alliance members by the places the event scripts number
 * them (0xC2, code 0x19): 0 us, then the others as they came (0x0DD)
 */
static const struct xi_member *member_placed(int place)
{
	int k = 0;

	for (int i = 0; place > 0 && i < g_zone.nmembers; ++i)
		if (g_zone.member[i].id != g_login.character && ++k == place)
			return &g_zone.member[i];
	return NULL;
}

uint32_t ev_mog_hosts(void)
{
	uint32_t mask = 0;

	for (int k = 1; k < 20; ++k) {
		const struct xi_member *p = member_placed(k);

		if (p && p->mog_open)
			mask |= 1u << k;
	}
	return mask;
}

uint32_t ev_mog_host(int place)
{
	const struct xi_member *p = member_placed(place);

	return p && p->mog_open ? p->id : 0;
}

const char *ev_member_name(int place)
{
	const struct xi_member *p = member_placed(place);

	return p ? p->name : "";
}

const char *ev_name_of(uint32_t id)
{
	if (id == g_login.character && me() && me()->name[0])
		return me()->name;
	return name_of(id);
}

const char *ev_name_in(int table, long number)
{
	/*
	 * 0x25 names items too, in the lines that count them, and 0x23 in
	 * the lists of 0xD4's
	 */
	if (table >= EV_ITEMS - 1 && table <= EV_ITEMS + 1 && number > 0 &&
	    number < 0x10000)
		return name_in(&g_item_names, (u16)number);
	if (table == EV_KEY_ITEMS && number >= 0 && number < 0x10000)
		return name_in(&g_key_item_names, (u16)number);
	if (table == EV_ZONES && number >= 0 && number < 0x10000)
		return name_in(&g_zone_names, (u16)number);
	return "";
}

const char *ev_item_counted(long item, long count)
{
	const char *name;

	if (item <= 0 || item >= 0x10000)
		return "";
	name = far_name(count == 1 ? &g_item_one : &g_item_many, (u16)item);
	return name[0] && strcmp(name, "?") ? name :
					      name_in(&g_item_names, (u16)item);
}

static u32 g_ev_nums, g_ev_answers, g_ev_strs;
static int g_ev_shown = EV_OFF;
static char g_ev_logged[1024];

/* the event's choices, as rows: line k of ev_choice()'s list */
static void ev_row(int k, struct row *r)
{
	const char *list, *s;
	int n, at;

	ev_choice(&list, &n, &at);
	s = list;
	for (int i = 0; i < k && s; ++i) {
		s = strchr(s, '\n');
		if (s)
			++s;
	}
	if (!s)
		return;
	while (*s == ' ')
		++s;
	snprintf(r->left, sizeof(r->left), "%.*s",
		 (int)(strchr(s, '\n') ? strchr(s, '\n') - s : strlen(s)), s);
}

static void show_ev_page(void)
{
	const char *list;
	int n, at;

	ev_choice(&list, &n, &at);
	if (g_ui) {
		page_list(ev_speaker() ? ev_name_of(ev_speaker()) : "Choose",
			  "", n, g_ev_at, g_ev_top, ev_row, "",
			  "A: choose  B: cancel");
		return;
	}
	on_tab(TAB_MAIN);
	printf("\x1b[20;0H");
	for (int r = 0; r < HP_ROWS + 2; ++r) {
		struct row w = { "", "", 0 };

		if (g_ev_top + r < n)
			ev_row(g_ev_top + r, &w);
		printf("%c %.36s\x1b[K\n", g_ev_top + r == g_ev_at ? '>' : ' ',
		       w.left);
	}
	on_tab(TAB_DEBUG);
}

/* the script's state shown: its choices page opened or shut */
static void ev_shown(int state)
{
	static char shown[256];
	const size_t half = sizeof(shown) / 2;
	int n, at;
	const char *list = NULL, *question;

	/* the next choices can follow the last at once: they show too */
	question = state == EV_ASK ? ev_choice(&list, &n, &at) : "";
	if (!list)
		list = "";
	if (state == g_ev_shown &&
	    (state != EV_ASK || (!strncmp(shown, question, half - 1) &&
				 !strncmp(shown + half, list, half - 1))))
		return;
	g_ev_shown = state;
	if (state == EV_ASK) {
		snprintf(shown, half, "%s", question);
		snprintf(shown + half, half, "%s", list);
		ev_choice(&list, &n, &g_ev_at);
		g_ev_top = g_ev_at >= PAGE_ROWS ? g_ev_at - PAGE_ROWS + 1 : 0;
		g_ev_page = 1;
		show_ev_page();
	} else if (g_ev_page) {
		g_ev_page = 0;
		page_closed();
		if (!g_ui)
			set_tab(g_tab);
	}
}

/*
 * The event's script, each frame: the server's numbers and answers in,
 * its replies out
 */
static void forget_said(void);
static void keep_greeting(void);

static void run_event(void)
{
	u32 option;
	int update;
	char typed[16];

	if (ev_state() == EV_OFF && g_ev_shown == EV_OFF)
		return;
	if (g_zone.event_nums != g_ev_nums) {
		const s32 *n = g_zone.event_num;

		g_ev_nums = g_zone.event_nums;
		g_zone.event_nums_held = 0;
		ev_numbers(n);
		log_line("event numbers %ld %ld %ld %ld %ld %ld %ld %ld\n",
			 (long)n[0], (long)n[1], (long)n[2], (long)n[3],
			 (long)n[4], (long)n[5], (long)n[6], (long)n[7]);
	}
	if (g_zone.event_string_changes != g_ev_strs) {
		g_ev_strs = g_zone.event_string_changes;
		ev_strings((const char (*)[16])g_zone.event_strings);
	}
	if (g_zone.event_answers != g_ev_answers) {
		g_ev_answers = g_zone.event_answers;
		ev_answered();
	}
	{
		static u64 last;
		u64 now = osGetTime();
		float dt = last ? (float)(now - last) / 1000.0f : 0.0f;

		last = now;
		ev_run(dt > 0.1f ? 0.1f : dt);
	}
	/* a line the event ends on, without waiting, is said too */
	if ((ev_state() == EV_TEXT || ev_state() == EV_OFF) && ev_text()[0] &&
	    strcmp(ev_text(), g_ev_logged)) {
		char line[600];

		snprintf(g_ev_logged, sizeof(g_ev_logged), "%s", ev_text());
		snprintf(line, sizeof(line), "%s%s%s",
			 ev_speaker() ? ev_name_of(ev_speaker()) : "",
			 ev_speaker() ? ": " : "", ev_text());
		for (char *c = line; *c; ++c)
			if (*c == '\n')
				*c = ' ';
		chat_line(0, line);
		log_line("event text: %.300s\n", line);
		/* the opening names itself as the camera pulls back */
		if (g_event_area == 541 && !g_event_title_at &&
		    strstr(line, "I must make haste"))
			g_event_title_at = osGetTime() + 2000;
		if (ev_speaker() && !ev_mouth_off(ev_speaker()))
			gear_talk(ev_speaker(),
				  ((int)strlen(ev_text()) + 20) / 20);
	}
	if (ev_string_reply(typed)) {
		xi_zone_event_text(&g_zone, typed);
		log_line("event text sent: %.16s\n", typed);
	}
	while (ev_reply(&option, &update)) {
		if (update == 2) {
			float pos[3];
			uint8_t dir;

			ev_reply_place(pos, &dir);
			xi_zone_event_place(&g_zone, option, pos, dir);
			log_line("event %u at %.1f %.1f %.1f, option %lu\n",
				 g_zone.event.id, pos[0], pos[1], pos[2],
				 (unsigned long)option);
			continue;
		}
		xi_zone_event_reply(&g_zone, option, update);
		log_line("event %u %s, option %lu\n", g_zone.event.id,
			 update ? "update" : "end", (unsigned long)option);
		if (!update)
			forget_said();
	}
	ev_shown(ev_state());
}

/* the line that shows, page by page, and the choices: the game's buttons */
static int g_talk_page;

static void ev_pad(u32 down)
{
	const char *list;
	int n, at;

	if (!down)
		return;
	if (ev_state() == EV_TEXT && down & (KEY_A | KEY_B)) {
		/* without ui.pak, the line is in the log: on at once */
		if (!g_ui)
			ev_next();
		++g_talk_page;
		return;
	}
	if (ev_state() != EV_ASK)
		return;
	ev_choice(&list, &n, &at);
	list_move(down, n, PAGE_ROWS, &g_ev_at, &g_ev_top);
	if (down & (KEY_A | KEY_B))
		log_line("event choice %d of %d%s: %.200s\n", g_ev_at, n,
			 down & KEY_A ? "" : " (cancelled)", list ? list : "");
	if (down & KEY_A)
		ev_pick(g_ev_at);
	else if (down & KEY_B)
		ev_pick(-1);
	else
		show_ev_page();
	if (down & (KEY_A | KEY_B))
		run_event();
}

static int start_event(const struct xi_event *ev)
{
	const struct xi_entity *m = me();

	ev_player(g_login.character, m ? m->name : "", g_zone.stats.job,
		  g_zone.stats.level, m ? m->race : 0);
	g_ev_nums = g_zone.event_nums;
	g_ev_answers = g_zone.event_answers;
	g_talk_page = 0;
	g_ev_logged[0] = 0;
	g_ev_strs = g_zone.event_string_changes;
	ev_strings(ev->strings);
	if (!ev_start(ev->npc, ev->index, ev->id, ev->num))
		return 0;
	run_event();
	return 1;
}

/*
 * A gathering point's scene plays our digging or cutting. The server
 * sends that emote to the others only, so it is played here.
 */
static void gather_motion(u32 npc)
{
	struct xi_emote m = { g_login.character, npc, 0, 0, 0 };
	int motion;

	m.emote = (u16)notice_gathering_emote(name_of(npc));
	motion = m.emote ? emote_motion(&m, g_zone.status) : -1;
	if (motion >= 0)
		gear_play(m.actor, motion);
}

/*
 * An event begun: a crystal's opens its menu, any other runs its
 * script (event.c). One with no script found is ended at once.
 */
static void events(void)
{
	const struct xi_event *ev = &g_zone.event;
	char line[64];

	if (g_zone.events == g_events_seen)
		return;
	g_events_seen = g_zone.events;
	prog_event(g_zone.zone, ev->id, (const u32 *)ev->num);
	log_line(
		"event %u from %08lx, numbers %ld %ld %ld %ld %ld %ld %ld %08lx\n",
		ev->id, ev->npc, (long)ev->num[0], (long)ev->num[1],
		(long)ev->num[2], (long)ev->num[3], (long)ev->num[4],
		(long)ev->num[5], (long)ev->num[6], (unsigned long)ev->num[7]);
	if (ev->id >= HP_EVENT && ev->id < HP_EVENT + HP_EVENTS) {
		way_known_load(g_login.character);
		if (ev->num[0])
			way_known_home_points(ev->num + 1);
		g_hp_page = 1;
		g_hp_at = g_hp_top = 0;
		show_hp();
		return;
	}
	/* a waypoint's menu: which are unlocked, and our kinetic units */
	if (ev->id >= WAYPOINT_EVENT && ev->id < WAYPOINT_EVENT + WAYPOINTS &&
	    !strncmp(name_of(ev->npc), "Waypoint", 8)) {
		s32 words[5] = { ev->num[1], ev->num[3], ev->num[4], ev->num[5],
				 ev->num[6] };

		way_known_load(g_login.character);
		way_known_waypoints(words, (u32)ev->num[0] >> 16);
	}
	if (ev->id == SG_EVENT) {
		way_known_load(g_login.character);
		way_known_guides(ev->num + 3);
		sg_open();
		return;
	}
	gather_motion(ev->npc);
	if (start_event(ev))
		return;
	log_line("event %u: no script\n", ev->id);
	xi_zone_event_reply(&g_zone, 0, 0);
	if (notice_gathering(name_of(ev->npc), ev->num))
		return;
	snprintf(line, sizeof(line), "event %u: not done here", ev->id);
	say_long(line);
}

/*
 * The Chat, Party and LS tabs' lines: all chat, the party's, the
 * linkshells', each on rows 0 to CHAT_ROWS - 1
 */
#define CHAT_ROWS 27
static struct {
	char line[CHAT_ROWS][41];
	u32 n;
} g_logs[3];

static void show_log(int which)
{
	u32 n = g_logs[which].n;

	g_tab_dirty = 1;
	if (!console_shows(TAB_CHAT + which))
		return;
	on_tab(TAB_CHAT + which);
	for (u32 r = 0; r < CHAT_ROWS; ++r) {
		u32 k = n > CHAT_ROWS ? n - CHAT_ROWS + r : r;

		printf("\x1b[%lu;0H%s\x1b[K", r,
		       k < n ? g_logs[which].line[k % CHAT_ROWS] : "");
	}
	on_tab(TAB_DEBUG);
}

static void add_log(int which, const char *line, u32 colour)
{
	size_t len = strlen(line);

	hist_add(1 + which, line, colour);
	for (size_t at = 0; at < len; at += 40)
		snprintf(g_logs[which].line[g_logs[which].n++ % CHAT_ROWS],
			 sizeof(g_logs[which].line[0]), "%.40s", line + at);
	show_log(which);
}

/* the game's colours of chat by its kind: say, shout, tell... */
static u32 chat_colour(u8 kind)
{
	return kind == 1  ? 0xFFA868FFu :
	       kind == 3  ? 0xFF98D8FFu :
	       kind == 4  ? 0x78E0FFFFu :
	       kind == 5  ? 0x98FF98FFu :
	       kind == 27 ? 0x98FFC8FFu :
	       kind == 26 ? 0xFFD848FFu :
			    UI_WHITE;
}

/* a line said, on the Main tab's log and the chat tabs it belongs to */
void chat_line(u8 kind, const char *line)
{
	u32 c = chat_colour(kind);
	int was = logchan_now();

	/* NPCs', events' and the game's own lines, for the steps */
	if (!kind)
		prog_chat(line);
	/* kind 0 is said by events and ours too: chats() marks real says */
	if (kind)
		logchan_set(logchan_of_kind(kind));
	say_coloured(line, c);
	logchan_set(was);
	add_log(0, line, c);
	if (kind == 4)
		add_log(1, line, c);
	if (kind == 5 || kind == 27)
		add_log(2, line, c);
}

/* the lines of chat come, with who said them and how */
static void npc_chat(const struct xi_chat *c);

#define SAID_BY 24 /* a speaker's name over the world, with its end */

/* the game's chat kinds that show no speaker (msg.lua's NS_ ones) */
static int no_speaker(u8 kind)
{
	return (kind >= 13 && kind <= 16) || kind == 28;
}

/*
 * A server script's NPC line sent to us alone comes in our own name, as
 * "Name : words". 1 for one, with where its words start in *words.
 */
static int script_line(const struct xi_chat *c, const char **words)
{
	const char *sep = strstr(c->text, " : ");

	if (g_zone.self_index >= XI_ENTITIES || !sep ||
	    sep - c->text >= SAID_BY ||
	    strncmp(c->name, g_zone.entity[g_zone.self_index].name,
		    sizeof(c->name)))
		return 0;
	if (words)
		*words = sep + 3;
	return 1;
}

/*
 * XI: Forever Offline (its service answered at sign-in, xifo.h): its
 * pages at sign-in and the Main Menu's Forever Offline page
 */
static int g_xifo;
/*
 * On a visit from a Forever Offline world: the server's own commands
 * (Squad, Camp, Help) work, the home's service (Co-op) does not
 */
static int g_xifo_away;
/* the service answered, but wants a newer app than this one */
static int g_xifo_old;

static int xifo_game(void)
{
	return g_xifo || g_xifo_away;
}

#define MATES 9
struct mate {
	int id, slot, race, face, mjob, sjob, level, sub, sub_level, role;
	int mode;
	int fixed; /* its look is set for good */
	int out; /* called, in the world with us */
	u32 fated; /* the jobs Fate gave a Randomized character's mate */
	int set; /* Forever Offline: its Rule Set, 0 for its job's rules */
	int prole; /* and its party role, as !gsq prs takes it */
	char name[16];
};
static const char *const g_roles[] = { "auto", "tank", "damage", "healer",
				       "support" };
static const char *const g_modes[] = { "balanced", "aggressive", "conserve" };
static int panel_line(const char *text);
static int help_line(const struct xi_chat *c);
static int type_text(const char *hint, char *text, size_t size);
static void xifo_tick(void);
static void xmate_again(void);
static void show_main(void);

static int blacklisted(const char *name);

static void chats(void)
{
	static u32 seen;

	if (g_zone.nchats - seen > XI_CHATS)
		seen = g_zone.nchats - XI_CHATS;
	for (; seen < g_zone.nchats; ++seen) {
		const struct xi_chat *c = &g_zone.chat[seen % XI_CHATS];
		const char *how = c->kind == 1	? "(shout) " :
				  c->kind == 3	? "(tell) " :
				  c->kind == 4	? "(party) " :
				  c->kind == 5	? "(ls) " :
				  c->kind == 27 ? "(ls2) " :
				  c->kind == 26 ? "(yell) " :
						  "";
		char line[200];

		/* the game shows nothing a blacklisted player says */
		if (c->name[0] && blacklisted(c->name))
			continue;
		/* the server says the panel's lines in our own name */
		if (g_zone.self_index < XI_ENTITIES &&
		    !strncmp(c->name, g_zone.entity[g_zone.self_index].name,
			     sizeof(c->name)) &&
		    panel_line(c->text))
			continue;
		if (help_line(c))
			continue;
		/* a script's line, in our name or none shown: its text alone */
		if (no_speaker(c->kind) || script_line(c, NULL))
			snprintf(line, sizeof(line), "%s", c->text);
		else
			snprintf(line, sizeof(line), "%s%s: %s", how, c->name,
				 c->text);
		logchan_set(logchan_of_kind(c->kind));
		chat_line(c->kind, line);
		logchan_set(LOG_SYSTEM);
		npc_chat(c);
	}
}

/*
 * What NPCs said outside an event, waiting over the world in turn
 * (talk_window) until A reads each through or B lets them all go
 */
#define SAID_LINES 8
#define FIRST_NPC 0x01000000 /* ids below are players' */
static struct said {
	char text[512], by[SAID_BY];
	int player; /* said by a player or a bot, not an NPC or a script */
} g_said[SAID_LINES];
static u32 g_said_first, g_said_end;
static int g_said_page, g_said_pages;

/* what NPCs said, let go when an event ends or a shop opens */
static void forget_said(void)
{
	g_said_first = g_said_end;
	g_said_page = 0;
}

/* only the newest line stays: a shop's greeting, shown while it is open */
static void keep_greeting(void)
{
	if (g_said_end - g_said_first > 1)
		g_said_first = g_said_end - 1;
	g_said_page = 0;
}

/* the line just written at g_said_end shown, unless it repeats the last */
static void said_keep(void)
{
	const struct said *s = &g_said[g_said_end % SAID_LINES];

	if (g_said_end != g_said_first) {
		const struct said *last =
			&g_said[(g_said_end - 1) % SAID_LINES];

		if (last != s && !strcmp(last->text, s->text) &&
		    !strcmp(last->by, s->by))
			return;
	}
	if (++g_said_end - g_said_first > SAID_LINES)
		g_said_first = g_said_end - SAID_LINES;
}
static void shops(void);
static void mog_menu(void);

/*
 * The zone's music for what goes on: dead, fighting (with a party or
 * alone), or the day's or the night's (night from 18:00 to 6:00)
 */
static void music(void)
{
	const u16 *m = g_zone.music;
	float hour = vana_hour();
	int slot = we_are_dead()		    ? XI_MUSIC_DEATH :
		   g_engaged && g_zone.nmembers > 1 ? XI_MUSIC_PARTY_BATTLE :
		   g_engaged			    ? XI_MUSIC_SOLO_BATTLE :
		   hour >= 6.0f && hour < 18.0f	    ? XI_MUSIC_DAY :
						      XI_MUSIC_NIGHT;

	audio_music(m[slot] ? m[slot] : m[XI_MUSIC_DAY]);
}

static void talks(void)
{
	static u32 seen;

	if (g_zone.ntalks - seen > XI_TALKS)
		seen = g_zone.ntalks - XI_TALKS;
	for (; seen < g_zone.ntalks; ++seen) {
		const struct xi_talk *t = &g_zone.talk[seen % XI_TALKS];
		struct said *s = &g_said[g_said_end % SAID_LINES];
		char line[600];

		ev_line_named(t->message, t->num, t->name, s->text,
			      sizeof(s->text));
		if (!s->text[0])
			snprintf(s->text, sizeof(s->text), "(line %u)",
				 t->message);
		snprintf(s->by, sizeof(s->by), "%s",
			 t->named ? ev_name_of(t->npc) : "");
		s->player = 0;
		snprintf(line, sizeof(line), "%s%s%s", s->by,
			 s->by[0] ? ": " : "", s->text);
		for (char *c = line; *c; ++c)
			if (*c == '\n' || *c == '\v')
				*c = ' ';
		chat_line(0, line);
		log_line("talk %08lx %u: %s\n", t->npc, t->message, line);
		/* the server's own notices come as from us: the log's alone */
		if (t->npc >= FIRST_NPC)
			said_keep();
	}
}

/*
 * A chat line from an NPC near us shows over the world too. Server
 * scripts send their own NPCs' words that way, the custom menus' among
 * them. Forever Offline's bots are NPCs to the client, so only what is
 * said to us or near us goes up: say, tell and emote. Their party and
 * linkshell lines stay in the log, as a player's do.
 */
static void npc_chat(const struct xi_chat *c)
{
	struct said *s = &g_said[g_said_end % SAID_LINES];
	const char *words;
	int npc = 0;

	if (script_line(c, &words)) {
		snprintf(s->text, sizeof(s->text), "%s", words);
		snprintf(s->by, sizeof(s->by), "%.*s",
			 (int)(words - 3 - c->text), c->text);
		s->player = 0;
		log_line("script chat %s: %s\n", s->by, s->text);
		said_keep();
		return;
	}
	if (c->kind != 0 && c->kind != 3 && c->kind != 8)
		return;
	for (int i = 0; i < XI_ENTITIES && !npc; ++i)
		npc = g_zone.entity[i].seen &&
		      g_zone.entity[i].id >= FIRST_NPC &&
		      !strncmp(g_zone.entity[i].name, c->name, 15);
	if (!npc)
		return;
	snprintf(s->text, sizeof(s->text), "%s", c->text);
	snprintf(s->by, sizeof(s->by), "%s", c->name);
	s->player = 1;
	log_line("npc chat %s: %s\n", c->name, c->text);
	said_keep();
}

/* A: the shown line's next page, or the next line; B: none */
static int said_pad(u32 down)
{
	if (g_said_first == g_said_end || !(down & (KEY_A | KEY_B)))
		return 0;
	if (down & KEY_A && g_said_page + 1 < g_said_pages) {
		++g_said_page;
		return 1;
	}
	g_said_first = down & KEY_B ? g_said_end : g_said_first + 1;
	g_said_page = 0;
	return 1;
}

/*
 * Each entity's casting, till when at the most (a spell's end comes as
 * its own action); a start plays its first motion, then the casting
 */
#define CAST_MS 15000
static u64 g_cast_until[XI_ENTITIES];

static int casting(u32 id, int begun)
{
	for (int i = 0; i < XI_ENTITIES; ++i)
		if (g_zone.entity[i].seen && g_zone.entity[i].id == id) {
			g_cast_until[i] = begun ? osGetTime() + CAST_MS : 0;
			return begun ? gear_play(id, GEAR_CAST_START) : 1;
		}
	return -1;
}

/* us or a party member's, as targets the D-pad's up and down reach */
/*
 * Whether we lead our party, or have none: then we may invite. Not in
 * the game's menus (it invites from Search, or /pcmd add), but on the
 * 3DS a player's target menu offers it, as typing is slow.
 */
static int we_lead(void)
{
	int others = 0;

	for (int k = 0; k < g_zone.nmembers; ++k) {
		if (g_zone.member[k].id == g_login.character)
			return g_zone.member[k].leader;
		++others;
	}
	return !others;
}

static int in_party(int i)
{
	if (i == g_zone.self_index)
		return 1;
	for (int k = 0; k < g_zone.nmembers; ++k)
		if (g_zone.member[k].index == i &&
		    g_zone.entity[i].id == g_zone.member[k].id &&
		    g_zone.entity[i].seen)
			return 1;
	return 0;
}

/* us and our party, trusts too: the last characters let go */
static int kept_char(u32 id)
{
	if (id == g_login.character)
		return 1;
	for (int k = 0; k < g_zone.nmembers; ++k)
		if (g_zone.member[k].id == id)
			return 1;
	return 0;
}

static const char *roe_name(u32 id);

/*
 * A basic message's text, its codes (tools/messages3ds.py) filled in
 * from it: entity 1 the actor, 2 the target; values 1 to 4 its numbers;
 * strings 1 and 2 the actor's and the target's names, 3 and 4 its own.
 * A standard message's text is from sysmes.bin, a battle message's from
 * messages.bin.
 */
static void basic_text(const struct xi_basic *b, char *out, size_t size)
{
	const char *t =
		name_in(b->standard ? &g_sysmes : &g_messages, b->message);
	size_t n = 0;

	if (b->standard && b->message == XI_STD_PASS) {
		snprintf(out, size, "%s passes on the %s.", b->string[1],
			 item_name((u16)b->number[0]));
		return;
	}

	if (!strcmp(t, "?")) {
		snprintf(out, size, "(%s %u: %lu, %lu)",
			 b->standard ? "system message" : "message", b->message,
			 (unsigned long)b->number[0],
			 (unsigned long)b->number[1]);
		return;
	}
	while (*t && n + 1 < size) {
		u8 c = (u8)*t++;
		u32 who = 0, value = 0;
		const char *put = NULL;
		char num[12];

		if (((c >= 1 && c <= 9) || (c >= 0x0B && c <= 0x10)) && *t) {
			u8 k = (u8)*t++;

			who = k == 1 ? b->actor : b->target;
			value = k >= 1 && k <= 4 ? b->number[k - 1] : 0;
			if (c == 0x0D && k >= 3 && k <= 4)
				put = b->string[k - 3];
			else if (c == 0x0D)
				put = name_of(who);
		}
		if (c == 1) {
			/* "The " but for a player */
			const char *end = strchr(t, 0x1f);

			if (!end)
				break;
			if (!is_player(who))
				for (; t < end && n + 1 < size; ++t)
					out[n++] = *t;
			t = end + 1;
			continue;
		}
		if (c == 4) {
			/* one of two, as the value is 1 or not */
			const char *mid = strchr(t, 0x1e);
			const char *end = mid ? strchr(mid, 0x1f) : NULL;
			const char *from = value == 1 ? t : mid + 1;
			const char *to = value == 1 ? mid : end;

			if (!end)
				break;
			for (; from < to && n + 1 < size; ++from)
				out[n++] = *from;
			t = end + 1;
			continue;
		}
		if (c == 2) {
			put = name_of(who);
		} else if (c == 3) {
			snprintf(num, sizeof(num), "%lu", (unsigned long)value);
			put = num;
		} else if (c == 5) {
			put = name_in(&g_words, (u16)value);
		} else if (c == 6) {
			put = item_name((u16)value);
		} else if (c == 7) {
			put = name_in(&g_spell_names, (u16)value);
		} else if (c == 8) {
			put = name_in(&g_ability_names, (u16)value);
		} else if (c == 9) {
			put = name_in(&g_statuses, (u16)value);
		} else if (c == 0x0B) {
			put = roe_name(value);
		} else if (c == 0x0C) {
			put = name_in(&g_key_item_names, (u16)value);
		} else if (c == 0x0E) {
			/* a merit, by its number halved (merits.bin's) */
			put = name_in(&g_merit_names, (u16)(2 * value));
		} else if (c == 0x0F) {
			/* a job point, by its number (jobpoints.bin's) */
			put = name_in(&g_jp_names, (u16)(2 * value));
		} else if (c == 0x10) {
			snprintf(num, sizeof(num), "%lu.%lu",
				 (unsigned long)value / 10,
				 (unsigned long)value % 10);
			put = num;
		} else if (c != 0x0D) {
			out[n++] = (char)c;
		}
		for (; put && *put && n + 1 < size; ++put)
			out[n++] = *put;
	}
	out[n] = 0;
}

/*
 * The compact log (Config's Log style): a battle message in few words,
 * us as "You", with an icon (struct log_mark) before it. A spell's start
 * and end share a line. 1 with the line in out, its colour in *colour.
 */
#define HURT_COLOUR 0xFF8C8CFFu
#define HEAL_COLOUR 0x96F096FFu
#define EFFECT_COLOUR 0xA0D2FFFFu
#define CAST_KEY 0x43000000u
#define SKILL_KEY 0x53000000u
static int g_log_compact = 1;
/* the Main tab's Bar button: off, the crossbar shows only with ZL or ZR */
static int g_xb_shown = 1;

static const char *who(u32 id)
{
	return id == g_login.character ? "You" : name_of(id);
}

static void mark_spell(u16 spell, u32 caster)
{
	const u8 *r = spell_row(spell);

	g_mark.icon = r && r[6] < 8 ? LOG_ELEMENT : LOG_NONE;
	g_mark.id = r ? r[6] : 0;
	g_mark.key = CAST_KEY | (caster & 0xFFFFFF);
}

static void mark_badge(int badge)
{
	g_mark.icon = LOG_BADGE;
	g_mark.id = (u16)badge;
}

static void mark_status(u32 status)
{
	g_mark.icon = LOG_STATUS;
	g_mark.id = (u16)status;
}

static int compact_line(const struct xi_basic *b, char *out, size_t size,
			u32 *colour)
{
	const char *a = who(b->actor), *t = who(b->target);
	long v1 = (long)b->number[0], v2 = (long)b->number[1];
	const char *s1 = name_in(&g_spell_names, (u16)v1);
	const char *s2 = name_in(&g_spell_names, (u16)v2);
	const char *j1 = name_in(&g_ability_names, (u16)v1);
	const char *e1 = name_in(&g_statuses, (u16)v1);
	const char *e2 = name_in(&g_statuses, (u16)v2);
	int hurt = b->target == g_login.character;
	int ability = v1 >= 512 ? BADGE_JA : BADGE_WS;

	memset(&g_mark, 0, sizeof(g_mark));
	*colour = LOG_COLOUR;
	switch (b->message) {
	case 1:
	case 67:
		snprintf(out, size, "%s > %s  %ld%s", a, t, v2,
			 b->message == 67 ? "!" : "");
		mark_badge(b->message == 67 ? BADGE_CRIT : BADGE_ATTACK);
		*colour = hurt ? HURT_COLOUR : LOG_COLOUR;
		break;
	case 15:
		snprintf(out, size, "%s > %s  miss", a, t);
		mark_badge(BADGE_MISS);
		*colour = UI_GREY;
		break;
	case 32:
		snprintf(out, size, "%s dodges", t);
		mark_badge(BADGE_MISS);
		*colour = UI_GREY;
		break;
	case 352:
	case 353:
		snprintf(out, size, "%s > %s  %ld%s", a, t, v2,
			 b->message == 353 ? "!" : "");
		mark_badge(BADGE_RANGED);
		*colour = hurt ? HURT_COLOUR : LOG_COLOUR;
		break;
	case 354:
		snprintf(out, size, "%s  miss", a);
		mark_badge(BADGE_RANGED);
		*colour = UI_GREY;
		break;
	case 3:
		snprintf(out, size, "%s: %s...", a, s2);
		mark_spell((u16)v2, b->actor);
		*colour = UI_GREY;
		break;
	case 327:
		snprintf(out, size, "%s: %s > %s...", a, s2, t);
		mark_spell((u16)v2, b->actor);
		*colour = UI_GREY;
		break;
	case 2:
	case 252:
		snprintf(out, size, "%s: %s > %s  %ld", a, s1, t, v2);
		mark_spell((u16)v1, b->actor);
		*colour = hurt ? HURT_COLOUR : LOG_COLOUR;
		break;
	case 7:
		snprintf(out, size, "%s: %s > %s  +%ld HP", a, s1, t, v2);
		mark_spell((u16)v1, b->actor);
		*colour = HEAL_COLOUR;
		break;
	case 230:
	case 237:
		snprintf(out, size, "%s: %s > %s  +%s", a, s1, t, e2);
		mark_spell((u16)v1, b->actor);
		*colour = EFFECT_COLOUR;
		break;
	case 236:
		snprintf(out, size, "%s: %s > %s  %s", a, s1, t, e2);
		mark_spell((u16)v1, b->actor);
		*colour = EFFECT_COLOUR;
		break;
	case 309:
		snprintf(out, size, "%s: %s > %s", a, s1, t);
		mark_spell((u16)v1, b->actor);
		break;
	case 100:
	case 101:
		snprintf(out, size, "%s: %s", a, j1);
		mark_badge(ability);
		break;
	case 102:
	case 103:
		snprintf(out, size, "%s: %s > %s  +%ld HP", a, j1, t, v2);
		mark_badge(ability);
		*colour = HEAL_COLOUR;
		break;
	case 185:
	case 187:
		snprintf(out, size, "%s: %s > %s  %ld%s", a, j1, t, v2,
			 b->message == 187 ? " drained" : "");
		mark_badge(ability);
		*colour = hurt ? HURT_COLOUR : LOG_COLOUR;
		break;
	case 194:
	case 242:
		snprintf(out, size, "%s: %s > %s  %s%s", a, j1, t,
			 b->message == 194 ? "+" : "", e2);
		mark_badge(ability);
		*colour = EFFECT_COLOUR;
		break;
	case 6:
		snprintf(out, size, "%s defeated %s", a, t);
		mark_badge(BADGE_KO);
		break;
	case 8:
		snprintf(out, size, "+%ld EXP", v1);
		mark_badge(BADGE_XP);
		*colour = HEAL_COLOUR;
		break;
	case 24:
	case 263:
	case 367:
		snprintf(out, size, "%s  +%ld HP", t, v2);
		*colour = HEAL_COLOUR;
		break;
	case 264:
		snprintf(out, size, "%s  %ld", t, v2);
		*colour = hurt ? HURT_COLOUR : LOG_COLOUR;
		break;
	case 205:
	case 203:
		snprintf(out, size, "%s  %s%s", t, b->message == 205 ? "+" : "",
			 e1);
		mark_status((u32)v1);
		*colour = EFFECT_COLOUR;
		break;
	case 266:
	case 280:
	case 270:
	case 277:
		snprintf(out, size, "%s  %s%s", t,
			 b->message == 266 || b->message == 280 ? "+" : "", e2);
		mark_status((u32)v2);
		*colour = EFFECT_COLOUR;
		break;
	case 206:
		snprintf(out, size, "%s  -%s", t, e1);
		mark_status((u32)v1);
		*colour = UI_GREY;
		break;
	case 38:
	case 53:
		snprintf(out, size,
			 b->message == 38 ? "%s skill +0.%ld" : "%s skill %ld",
			 name_in(&g_words, (u16)v1), v2);
		mark_badge(BADGE_SKILL);
		g_mark.key = SKILL_KEY | (u32)(v1 & 0xFFFF);
		*colour = HEAL_COLOUR;
		break;
	default:
		return 0;
	}
	return 1;
}

/* the game's own words of a message, for the steps (progress.c) */
static void steps_hear(char *text)
{
	char *line = text;

	while (line) {
		char *next = strchr(line, '\n');

		if (next)
			*next++ = 0;
		if (*line)
			prog_chat(line);
		line = next;
	}
}

static void say_lines(char *text);

/* message b, its game words in game: in the log compact, or as they are */
static void say_message(const struct xi_basic *b, char *game)
{
	char line[160];
	u32 colour;

	if (!b->standard && g_log_compact &&
	    compact_line(b, line, sizeof(line), &colour)) {
		steps_hear(game);
		say_coloured(line, colour);
		return;
	}
	memset(&g_mark, 0, sizeof(g_mark));
	say_lines(game);
}

/* each line of text in the chat */
static void say_lines(char *text)
{
	char *line = text;

	while (line) {
		char *next = strchr(line, '\n');

		if (next)
			*next++ = 0;
		if (*line)
			say_long(line);
		line = next;
	}
}

/* an entity's status by id, ours for us; 0 for none */
static int status_of(u32 id)
{
	if (id == g_zone.login->character)
		return g_zone.status;
	for (int i = 0; i < XI_ENTITIES; ++i)
		if (g_zone.entity[i].seen && g_zone.entity[i].id == id)
			return g_zone.entity[i].status;
	return 0;
}

/*
 * A dig (0x02F): the chocobo digs, and its rider leans with it. Only a
 * chocobo's files have a dig; LandSandBoat lets any mount dig.
 */
static void dug(void)
{
	static u32 seen;

	if (seen == g_zone.digs)
		return;
	seen = g_zone.digs;
	log_line("dig: %08lx\n", g_zone.dig_actor);
	if (status_of(g_zone.dig_actor) != ON_CHOCOBO)
		return;
	gear_play(MOUNT_ID(g_zone.dig_actor), GEAR_ATTACK);
	gear_play(g_zone.dig_actor, gear_named("qdg"));
}

/*
 * The emotes that came (0x05A), each played on whoever sent it and its
 * line said
 */
static void emotes(void)
{
	static u32 seen;
	char line[128];

	dug();

	if (g_zone.nemotes - seen > XI_EMOTES)
		seen = g_zone.nemotes - XI_EMOTES;
	for (; seen != g_zone.nemotes; ++seen) {
		const struct xi_emote *m = &g_zone.emotes[seen % XI_EMOTES];
		int motion = emote_motion(m, status_of(m->actor));
		int played = motion >= 0 && gear_play(m->actor, motion);

		emote_text(m, name_of(m->actor),
			   m->target && m->target != m->actor ?
				   name_of(m->target) :
				   NULL,
			   line, sizeof(line));
		/* LandSandBoat's chat kind of an emote's line */
		if (line[0])
			chat_line(8, line);
		log_line(
			"emote /%s from %08lx at %08lx, mode %u, param %u: %s\n",
			emote_name(m->emote), m->actor, m->target, m->mode,
			m->param,
			motion < 0 ? "no motion" :
			played	   ? "played" :
				     "not played");
	}
}

#define MSG_CANNOT_ATTACK 446 /* "You cannot attack that target." */

/* the basic messages that came, each line of each in the chat */
static void basic_messages(void)
{
	static u32 seen;
	char text[256];

	if (g_zone.nbasics - seen > XI_BASICS)
		seen = g_zone.nbasics - XI_BASICS;
	for (; seen < g_zone.nbasics; ++seen) {
		const struct xi_basic *b = &g_zone.basics[seen % XI_BASICS];

		basic_text(b, text, sizeof(text));
		log_line("basic %u: %s\n", b->message, text);
		say_message(b, text);
		/*
		 * the server refused our attack, so we never engaged: B and
		 * the D-pad change the target again
		 */
		if (!b->standard && b->message == MSG_CANNOT_ATTACK &&
		    g_engaged) {
			g_engaged = 0;
			g_fought = 0;
		}
	}
}

/*
 * An action's battle message, as the game words it: value 1 the spell
 * or ability, value 2 the damage. 0 when its message has no text.
 */
static int action_text(const struct xi_action *a, char *out, size_t size)
{
	struct xi_basic b = {
		a->actor, a->target, { a->arg, a->value }, a->message
	};

	/* job abilities' names follow the weapon skills' */
	if (a->category == 6)
		b.number[0] += 512;
	if (!a->message || !strcmp(name_in(&g_messages, a->message), "?"))
		return 0;
	basic_text(&b, out, size);
	return 1;
}

/*
 * Whether a battle message says its target takes damage: a spell's, a
 * weapon skill's, a skillchain's or a melee or ranged hit's
 */
static int deals_damage(u16 message)
{
	const char *t = name_in(&g_messages, message);

	return strstr(t, "of damage") &&
	       (strstr(t, "takes") || strstr(t, "hits"));
}

#define MELEE_RFX 20000
/*
 * A weapon skill's or job ability's recorded effect: WS_RFX + its category
 * 3 animation (weapon skills, and abilities such as Jump that come as
 * one), JA_RFX + its category 6 animation, and DANCE_RFX and RUNE_RFX + a
 * dancer's (14) or rune fencer's (15). ADDED_RFX + an added effect's kind
 * (an en-spell's burst), RANGED_RFX + the ranged weapon's skill.
 */
#define WS_RFX 30000
#define JA_RFX 31000
#define ADDED_RFX 32000
#define RANGED_RFX 33000
#define DANCE_RFX 34000
#define RUNE_RFX 35000
/* a trust or pet arriving where it stands */
#define ARRIVAL_RFX 36000
#define SKILL_BOW 25

/* landing: a later target's, whose sounds the first one's stand for */
static void effect_on(int number, u32 actor, u32 on, int landing)
{
	const float *at = place_of(on);

	if (!at)
		return;
	rfx_play(number, actor, on, at, landing);
	if (!landing)
		spell_sounds(number);
}

static void action_effect(const struct xi_action *a, int landing)
{
	int base = a->category == 3  ? WS_RFX :
		   a->category == 14 ? DANCE_RFX :
		   a->category == 15 ? RUNE_RFX :
				       JA_RFX;

	effect_on(base + a->anim, a->actor, a->target ? a->target : a->actor,
		  landing);
}

/*
 * Our ranged weapon's skill (25 bow, 26 gun, 27 throwing). Others' is not
 * sent, only its model, so theirs shows as a bow's.
 */
static int ranged_skill(u32 actor)
{
	const struct xi_worn *w = &g_zone.worn[2];
	const u8 *r;

	if (actor != g_login.character || !w->slot || w->bag >= XI_BAGS ||
	    w->slot >= XI_BAG_SLOTS || g_gear_row < 16)
		return SKILL_BOW;
	r = gear_row(g_zone.bag[w->bag][w->slot].id);
	return r && r[14] >= SKILL_BOW && r[14] <= SKILL_BOW + 2 ? r[14] :
								   SKILL_BOW;
}

/* an added effect's line: its value the message's third number */
static void added_text(const struct xi_action *a)
{
	struct xi_basic b = {
		a->actor, a->target, { 0, 0, a->added_value }, a->added_message
	};
	char line[200];

	if (!a->added_message ||
	    !strcmp(name_in(&g_messages, a->added_message), "?"))
		return;
	basic_text(&b, line, sizeof(line));
	say_message(&b, line);
}

/*
 * The target's reaction (spikes, a counter): the attacker the actor, the
 * damage the message's fourth value
 */
static void react_text(const struct xi_action *a)
{
	struct xi_basic b = { a->actor,
			      a->target,
			      { 0, 0, 0, a->react_value },
			      a->react_message };
	char line[200];

	if (!a->react_message ||
	    !strcmp(name_in(&g_messages, a->react_message), "?"))
		return;
	basic_text(&b, line, sizeof(line));
	say_message(&b, line);
}

/*
 * A melee hit lands as its swing reaches the target: the target
 * flinches and cries then, as the spark shows and its sounds play
 * (its effect's lead_ms). LATER_HITS wait at once.
 */
#define LATER_HITS 8
static struct {
	u64 due;
	u32 id; /* 0: none waiting */
} g_later_hit[LATER_HITS];

static void hit_later(u32 id, u32 ms)
{
	for (int i = 0; i < LATER_HITS; ++i)
		if (!g_later_hit[i].id) {
			g_later_hit[i].due = osGetTime() + ms;
			g_later_hit[i].id = id;
			return;
		}
	gear_play(id, GEAR_HIT);
	monster_heard(id, MONSTER_IS_HIT);
}

static void hits_due(void)
{
	u64 now = osGetTime();

	for (int i = 0; i < LATER_HITS; ++i)
		if (g_later_hit[i].id && now >= g_later_hit[i].due) {
			gear_play(g_later_hit[i].id, GEAR_HIT);
			monster_heard(g_later_hit[i].id, MONSTER_IS_HIT);
			g_later_hit[i].id = 0;
		}
}

/* how long effect number takes to reach where it lands, if made */
static u32 rfx_lead(int number)
{
	const struct rfx_spell *r = number ? rfx_kept(number) : NULL;

	return r ? r->lead_ms : 0;
}

/* our hit's and critical hit's effects read before the first lands */
static void melee_ahead(const struct xi_entity *e)
{
	int kind = gear_battle_kind(e->race, e->look);

	if (kind < 0)
		return;
	rfx_spell(MELEE_RFX + kind * 2);
	rfx_spell(MELEE_RFX + kind * 2 + 1);
}

/* a player's melee hit's effect: its number, or 0 when it has none */
static int melee_spark(const struct xi_action *a)
{
	const float *at = place_of(a->target);

	for (int i = 0; at && i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		int kind, number;

		if (!e->seen || e->id != a->actor || !e->is_player)
			continue;
		kind = gear_battle_kind(e->race, e->look);
		if (kind < 0)
			return 0;
		number = MELEE_RFX + kind * 2 + (a->crit || a->message == 67);
		rfx_play(number, a->actor, a->target, at, 0);
		return number;
	}
	return 0;
}

static u64 g_cast_from;
static u32 g_cast_ms;
/*
 * When each of our spells can be cast again (osGetTime()): its recast
 * from when it was cast, as the spell's data gives it. The server does
 * not send spells' recasts, and what shortens them is not counted.
 */
#define SPELLS_KNOWN 1024
static u64 g_spell_ready[SPELLS_KNOWN];

/* the milliseconds till spell id can be cast again, 0 when it can */
static u64 g_recasts_shown;

/*
 * Our job abilities' recasts. 0x119 names its timers by the game's
 * recast ids, not by ability: the timer that starts after an ability is
 * used is taken as that ability's (one more than its id; 0 not known).
 */
static u8 g_ability_timer[1024];
static u16 g_ability_used;
static u64 g_ability_used_at, g_recasts_at;
static u32 g_recasts_seen;
static u8 g_timer_was[256];

static void ability_used(u16 id)
{
	g_ability_used = id;
	g_ability_used_at = osGetTime();
}

/* 0x119 taken: a timer new since the last one is the ability's used */
static void recasts_came(void)
{
	u8 running[256] = { 0 };

	if (g_zone.recasts == g_recasts_seen)
		return;
	g_recasts_seen = g_zone.recasts;
	g_recasts_at = osGetTime();
	for (int i = 0; i < 31; ++i)
		if (g_zone.recast_left[i])
			running[g_zone.recast_id[i]] = 1;
	if (g_ability_used && g_ability_used < 1024 &&
	    g_recasts_at - g_ability_used_at < 3000)
		for (int t = 0; t < 256; ++t)
			if (running[t] && !g_timer_was[t]) {
				g_ability_timer[g_ability_used] = (u8)(t + 1);
				g_ability_used = 0;
				break;
			}
	memcpy(g_timer_was, running, sizeof(running));
}

/* the milliseconds till job ability id can be used again, as known */
static u32 ability_wait(u16 id)
{
	u64 gone = osGetTime() - g_recasts_at;

	const u8 *row = id < 1024 ? ability_row(id) : NULL;
	int timer = row				     ? row[4] :
		    id < 1024 && g_ability_timer[id] ? g_ability_timer[id] - 1 :
						       -1;

	if (timer < 0)
		return 0;
	for (int i = 0; i < 31; ++i)
		if (g_zone.recast_id[i] == timer &&
		    g_zone.recast_left[i] * 1000u > gone)
			return (u32)(g_zone.recast_left[i] * 1000u - gone);
	return 0;
}

static u32 spell_wait(u16 id)
{
	u64 now = osGetTime();

	return id < SPELLS_KNOWN && g_spell_ready[id] > now ?
		       (u32)(g_spell_ready[id] - now) :
		       0;
}

/* our spell begun (its number the value), or stopped */
static void cast_begun(const struct xi_action *a)
{
	const u8 *r = spell_row((u16)a->value);

	g_cast_from = 0;
	if ((a->message == 3 || a->message == 327) && r && r[4]) {
		g_cast_from = osGetTime();
		g_cast_ms = r[4] * 250u;
	}
}

/*
 * A player's ranged attack: its aim (12, RANGED_STOP when it is cut
 * short), held at its end until its shot (2). Both are by the ranged
 * weapon's kind (tools/gear3ds.py's RANGED_KINDS). The motion played,
 * or -1.
 */
#define RANGED_STOP 0x676C7073u /* "splg" */
static int ranged_part(const struct xi_action *a)
{
	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		char name[12];
		int kind;

		if (!e->seen || e->id != a->actor || !e->is_player)
			continue;
		g_aiming[i] = a->category == 12 && a->arg != RANGED_STOP;
		if (a->category == 12 && !g_aiming[i]) {
			gear_still(e->id);
			return -1;
		}
		kind = gear_ranged_kind(e->race, e->look);
		if (kind < 0)
			return -1;
		snprintf(name, sizeof(name), "%s%x",
			 a->category == 12 ? "lc" : "ls", kind);
		return gear_play(e->id, gear_named(name));
	}
	return -1;
}

/*
 * The actor's part of an action, once on its first result: a melee
 * round (1) or a monster's skill (11) swung; a spell begun (8, "starts
 * casting" 3 on itself or 327 on another, else stopped) and finished
 * (4); a ranged aim (12) and shot (2). The motion played, or -1.
 */
static int actor_part(const struct xi_action *a, u32 me)
{
	int played = -1;

	if (a->category == 1)
		played = gear_play(a->actor, GEAR_ATTACK + g_actions_seen % 3);
	else if (a->category == 11)
		played = gear_play(a->actor, GEAR_ATTACK3);
	/* a weapon skill: an attack until its own motion is drawn */
	else if (a->category == 3 && is_player(a->actor))
		played = gear_play(a->actor, GEAR_ATTACK3);
	else if (a->category == 8)
		played =
			casting(a->actor, a->message == 3 || a->message == 327);
	if (a->category == 8 && a->actor == me)
		cast_begun(a);
	else if (a->category == 4 && a->actor == me)
		g_cast_from = 0;
	if (a->category == 4 && a->actor == me && a->arg < SPELLS_KNOWN &&
	    spell_row((u16)a->arg))
		g_spell_ready[a->arg] =
			osGetTime() + spell_row((u16)a->arg)[5] * 250u;
	if (a->category == 4 && casting(a->actor, 0) >= 0)
		played = gear_play(a->actor, GEAR_CAST_END);
	if (a->category == 12 || a->category == 2)
		played = ranged_part(a);
	return played;
}

static void battle(void)
{
	static int was_dead;
	u32 me = g_login.character;

	/* a target dead or gone, or we are: the server stops the fight */
	if (we_are_dead())
		g_engaged = 0;
	if (we_are_dead() != was_dead) {
		was_dead = we_are_dead();
		say_long(was_dead ? "You were defeated. A, A: return home." :
				    "You are back on your feet.");
		add_log(0, was_dead ? "You were defeated." : "You got up.",
			LOG_COLOUR);
		show_health();
	}
	if (g_target >= 0 && !targetable(g_target) && !in_party(g_target)) {
		g_target = -1;
		g_engaged = 0;
		g_menu = 0;
		show_menu();
	}

	if (g_zone.nactions - g_actions_seen > XI_ACTIONS)
		g_actions_seen = g_zone.nactions - XI_ACTIONS;
	for (; g_actions_seen < g_zone.nactions; ++g_actions_seen) {
		const struct xi_action *a =
			&g_zone.actions[g_actions_seen % XI_ACTIONS];
		int hit = a->message == 1 || a->message == 67;
		/* a ranged attack's hit, critical or not */
		int shot = a->category == 2 &&
			   (a->message == 352 || a->message == 353);
		char line[200];

		int played = -1, flinched = -1, spark = 0;
		/* another hit on the same target: its effect plays already */
		int again = a->later && g_actions_seen &&
			    g_zone.actions[(g_actions_seen - 1) % XI_ACTIONS]
					    .target == a->target;
		u32 lead = 0;
		u64 from = svcGetSystemTick();

		if (!a->later)
			played = actor_part(a, me);
		/*
		 * a player's melee hit: the PC's spark on what it hits, by its
		 * weapon's battle kind (MELEE_RFX + kind * 2, + 1 critical)
		 */
		if (a->category == 1 && hit && a->target)
			spark = melee_spark(a);
		/* the sounds: a player's swing, a monster's cry and its hurt */
		lead = rfx_lead(spark);
		if (spark)
			spell_sounds(spark);
		else if (a->category == 1 && is_player(a->actor) && !a->later)
			sound_later(SWING_SOUND, SWING_MS);
		if ((a->category == 1 || a->category == 11) && !a->later)
			monster_heard(a->actor, MONSTER_ATTACKS);
		if (a->target && (hit || deals_damage(a->message)) && !lead)
			monster_heard(a->target, MONSTER_IS_HIT);
		/*
		 * a spell finished on its target: its effect there. Off until
		 * the effects are recorded from the PC client's own drawing.
		 */
		if (SPELL_EFFECTS && a->category == 4 && a->target) {
			const float *at = place_of(a->target);

			if (at)
				fx_play((int)a->arg, at);
		}
		/* the recorded effect and sounds where it lands; the glow */
		if (a->category == 4 && a->target && a->anim && !again)
			effect_on(a->anim, a->actor, a->target, a->later);
		if ((a->category == 3 || a->category == 6 ||
		     a->category == 14 || a->category == 15) &&
		    a->anim && !again)
			action_effect(a, a->later);
		if (shot && a->target && !again)
			effect_on(RANGED_RFX + ranged_skill(a->actor), a->actor,
				  a->target, a->later);
		if (a->added && a->target)
			effect_on(ADDED_RFX + a->added, a->actor, a->target, 0);
		if (a->target && lead)
			hit_later(a->target, lead);
		else if (a->target &&
			 (hit || shot ||
			  (a->category == 3 && deals_damage(a->message))))
			flinched = gear_play(a->target, GEAR_HIT);
		log_line("action %08lx %u/%u on %08lx: %lu, %d %d, %lu ms\n",
			 a->actor, a->category, a->message, a->target, a->value,
			 played, flinched,
			 (unsigned long)((svcGetSystemTick() - from) /
					 (SYSCLOCK_ARM11 / 1000)));
		if (a->actor == me && a->target)
			g_foe = a->target;
		else if (a->target == me)
			g_foe = a->actor;
		if (a->category == 1 && hit)
			snprintf(line, sizeof(line), "%s %s %s: %lu",
				 name_of(a->actor),
				 a->message == 67 ? "crits" : "hits",
				 name_of(a->target), a->value);
		else if (a->category == 1)
			snprintf(line, sizeof(line), "%s misses %s",
				 name_of(a->actor), name_of(a->target));
		/*
		 * a spell finished (4: its number the argument; 8 began it,
		 * its number the value), a weapon skill (3), a job ability (6)
		 */
		else if (a->category == 4)
			snprintf(line, sizeof(line), "%s: %s on %s: %lu",
				 name_of(a->actor),
				 name_in(&g_spell_names, (u16)a->arg),
				 name_of(a->target), a->value);
		else if (a->category == 8)
			snprintf(line, sizeof(line), "%s casts %s",
				 name_of(a->actor),
				 name_in(&g_spell_names, (u16)a->value));
		else if (a->category == 3)
			snprintf(line, sizeof(line), "%s: %s on %s: %lu",
				 name_of(a->actor),
				 name_in(&g_ability_names, (u16)a->arg),
				 name_of(a->target), a->value);
		else if (a->category == 6)
			snprintf(line, sizeof(line), "%s: %s on %s",
				 name_of(a->actor),
				 name_in(&g_ability_names, (u16)(512 + a->arg)),
				 name_of(a->target));
		else
			snprintf(line, sizeof(line), "%s: %u/%u on %s: %lu",
				 name_of(a->actor), a->category, a->message,
				 name_of(a->target), a->value);
		if (a->category == 12 && !a->message) {
			/* a shot begun says nothing: its result (2) does */
		} else if (action_text(a, line, sizeof(line))) {
			struct xi_basic b = { a->actor,
					      a->target,
					      { a->arg, a->value },
					      a->message };

			/* job abilities' names follow the weapon skills' */
			if (a->category == 6)
				b.number[0] += 512;
			g_later_line = a->later;
			say_message(&b, line);
			g_later_line = 0;
		} else {
			say_long(line);
		}
		if (a->added)
			added_text(a);
		if (a->react)
			react_text(a);
	}
}

/* the target on row 12, our HP and the last we fought on row 13 */
static void show_health(void)
{
	const struct xi_entity *foe = NULL;

	g_tab_dirty = 1;
	if (!console_shows(TAB_MAIN))
		return;
	on_tab(TAB_MAIN);
	if (we_are_dead())
		printf("\x1b[2;0Hyou are dead: A, A returns home\x1b[K\n");
	else if (g_target >= 0)
		printf("\x1b[2;0H%s %.15s %u%%, %.1f away\x1b[K\n",
		       g_engaged ? "fighting" : "target",
		       g_zone.entity[g_target].name[0] ?
			       g_zone.entity[g_target].name :
			       "a monster",
		       g_zone.entity[g_target].hpp, distance_to(g_target));
	else
		printf("\x1b[2;0HA: target, L: autorun\x1b[K\n");

	for (int i = 0; g_foe && i < XI_ENTITIES; ++i)
		if (g_zone.entity[i].seen && g_zone.entity[i].id == g_foe)
			foe = &g_zone.entity[i];
	printf("\x1b[3;0HHP %lu (%u%%) MP %lu TP %lu", g_zone.hp, g_zone.hpp,
	       g_zone.mp, g_zone.tp);
	if (foe)
		printf(", %.12s %u%%", foe->name[0] ? foe->name : "foe",
		       foe->hpp);
	printf("\x1b[K\n");
	on_tab(TAB_DEBUG);
}

/*
 * A frame whose work before drawing took long: how long each part took,
 * mark the ticks at its start, after the net, the cells, the crowd and
 * the gear, then mark[4] where the net began and mark[5] its end
 */
static void trades(void);
static void invites(void);
static void pf_news(void);
static int pf_page(int page);
static int pf_rows(void);
static void page_pf(void);
static void pf_pad(u32 down);
static void res_offers(void);
static void pool_news(void);
static void fish_game(void);
static void inspects(void);
static void bazaar_news(void);
static void dbox_news(void);
static void scan_news(void);
static void ls_news(void);
static void bazaar_sales(void);
static void mog_watch(void);
static void page_scan(void);
static void scan_pad(u32 down);
static void page_bazaar(void);
static void bazaar_pad(u32 down);
static int bazaar_rows(void);
#define SETS 20
#define SEA_MOST 64
static struct xi_seek g_sea[SEA_MOST];
static int g_nsea, g_sea_total;
static void page_sea(void);
static void sea_tell(void);
static int mount_count(void);
static void page_black(void);
static void blacklist_command(const char *what);
static void black_news(void);
static void page_mounts(void);
static void mount_call(void);
static void mount_named(const char *name);
static void search_players(const char *what);
static void search_unity(const char *what, int unity);
static void page_sets(void);
static void sets_pad(u32 down);

#define SLOW_MS 30
/* net_frame's last: the poll, the entities, battle(), the rest */
static u64 g_net_part[4];

/*
 * The top screen's part of a frame, when slow: the pages kept up to date,
 * the HUD laid out, its drawing, the map. top[] marks where each ends.
 */
static void slow_top(u64 from, const u64 top[3], u64 to)
{
	const float tick_ms = 1000.0f / SYSCLOCK_ARM11;

	if ((to - from) * tick_ms < SLOW_MS)
		return;
	log_line("slow top: pages %.1f, hud %.1f, drawn %.1f, map %.1f ms\n",
		 (top[0] - from) * tick_ms, (top[1] - top[0]) * tick_ms,
		 (top[2] - top[1]) * tick_ms, (to - top[2]) * tick_ms);
}

static void slow_frame(const u64 mark[6])
{
	const float tick_ms = 1000.0f / SYSCLOCK_ARM11;
	int cells_read = col_reads();

	if ((mark[5] - mark[0]) * tick_ms < SLOW_MS)
		return;
	if (cells_read)
		log_line("collision cells read: %d\n", cells_read);
	log_line("slow frame: input %.1f, net %.1f, cells %.1f, ",
		 (mark[4] - mark[0]) * tick_ms, (mark[1] - mark[4]) * tick_ms,
		 (mark[2] - mark[1]) * tick_ms);
	log_line("crowd %.1f, gear %.1f ms ", (mark[3] - mark[2]) * tick_ms,
		 (mark[5] - mark[3]) * tick_ms);
	log_line("(net: poll %.1f, entities %.1f, ", g_net_part[0] * tick_ms,
		 g_net_part[1] * tick_ms);
	log_line("battle %.1f, the rest %.1f)\n", g_net_part[2] * tick_ms,
		 g_net_part[3] * tick_ms);
}

/* where each rider was put on its mount, and its mount, for ride() */
static float g_ride_at[XI_ENTITIES][3], g_mount_at[XI_ENTITIES][3];

/*
 * A rider: its mount where it stands, walking or running as it does,
 * and the rider on it, playing its race's motions for that mount
 * (gear_rider()). As the PC client does each frame, the rider's sit
 * point goes to the mount's seat, as both were last posed; until they
 * are, the rider stands where the seat's offset puts it. 1, or 0 when
 * there is no such mount.
 */
static int ride(int i, const struct xi_entity *e, const float at[3], float yaw,
		int motion, float rate)
{
	static const char *const how[] = { "hi", "lk", "un" };
	static const int moves[] = { GEAR_IDLE, GEAR_WALK, GEAR_RUN };
	int mount = e->status == ON_CHOCOBO ? 0 : e->mount;
	int pace = motion == GEAR_WALK				   ? 1 :
		   motion == GEAR_RUN || motion == GEAR_BATTLE_RUN ? 2 :
								     0;
	struct gear_seat s;
	float on[3], seat[3], sit[3], a = 1.5707963f - yaw;
	int set = gear_rider(mount, e->race, &s);
	char name[4];

	if (set < 0)
		return 0;
	if (g_ridden[i] == MOUNT_ID(e->id) &&
	    gear_point(g_ridden[i], s.seat_bone, s.seat, seat) &&
	    gear_point(e->id, s.sit_bone, s.sit, sit)) {
		/* the seat moves on with the mount since it was posed */
		for (int k = 0; k < 3; ++k)
			on[k] = g_ride_at[i][k] + seat[k] - sit[k] + at[k] -
				g_mount_at[i][k];
	} else {
		/* the offset turned as gear.c turns the mount */
		on[0] = at[0] + s.off[0] * cosf(a) - s.off[2] * sinf(a);
		on[1] = at[1] + s.off[1];
		on[2] = at[2] + s.off[0] * sinf(a) + s.off[2] * cosf(a);
	}
	memcpy(g_ride_at[i], on, sizeof(on));
	memcpy(g_mount_at[i], at, sizeof(on));
	snprintf(name, sizeof(name), "%c%s", set ? '0' + set : 'q', how[pace]);
	g_ridden[i] = MOUNT_ID(e->id);
	gear_set_mount(g_ridden[i], mount, at, yaw, moves[pace], rate, s.size);
	return gear_set(e->id, e->race, e->look, on, yaw + s.turn,
			gear_named(name), rate);
}

/* a mount drawn for entity i let go, when it is no longer ridden */
static void unride(int i)
{
	if (g_ridden[i])
		gear_remove(g_ridden[i]);
	g_ridden[i] = 0;
}

/*
 * A fishing rod (tools/mounts3ds.py): a model of its own, mount
 * ROD_FIRST + ROD_BLOCK * the angler's skeleton group + the rod's model
 * (the Look's ranged), drawn where the angler stands only while they
 * fish, as the PC client does, playing fh0 to fhd as the angler plays
 * them. They are in the model's places g_rod_slot (mounts3ds.py's
 * ROD_SLOTS).
 */
#define ROD_ID(id) ((id) | 0x40000000u)
#define ROD_FIRST 0x400
#define ROD_BLOCK 32
static const u8 g_rod_slot[] = { 3,  9,	 10, 11, 13, 14, 15,
				 16, 17, 18, 19, 20, 21, 22 };
/* the skeleton groups of the races 1 to 8 (tools/gear3ds.py's ROD_GROUP) */
static const u8 g_rod_group[] = { 0, 0, 1, 2, 3, 4, 4, 5, 6 };

/* the rod's place for an angler's fishing motion, or -1 */
static int rod_slot(int motion)
{
	static const struct {
		int motion;
		u8 fh;
	} fh[] = {
		{ GEAR_FISH, 0x0 },	      { GEAR_FISH_WAIT, 0x1 },
		{ GEAR_FISH_FIGHT, 0xb },     { GEAR_FISH_FIGHT2, 0xc },
		{ GEAR_FISH_FIGHT3, 0xd },    { GEAR_FISH_CATCH, 0x3 },
		{ GEAR_FISH_ROD_BREAK, 0x5 }, { GEAR_FISH_LINE_BREAK, 0x6 },
		{ GEAR_FISH_MONSTER, 0x7 },   { GEAR_FISH_STOP, 0x9 },
		{ GEAR_FISH_DONE, 0x4 },      { GEAR_FISH_BROKEN, 0xa },
	};

	for (size_t k = 0; k < ARRAY_SIZE(fh); ++k)
		if (fh[k].motion == motion)
			return g_rod_slot[fh[k].fh];
	return -1;
}

/*
 * Entity i's chair while it sits in one, and while it stands up from it.
 * The chair holds its one pose (tools/mounts3ds.py). The rise starts a
 * frame late, or later on its first read, so the chair waits for it.
 */
#define CHAIR_ID(id) ((id) | 0x20000000u)
#define CHAIR_FIRST 0x600
#define RISE_WAIT_MS 500
static u64 g_chair_left[XI_ENTITIES];
static void sit_chair(int i, const struct xi_entity *e, const float at[3],
		      float yaw)
{
	int rise = gear_named("ci2");
	float time;

	if (IN_CHAIR(e->status)) {
		g_chair_n[i] = e->status - SITCHAIR + 1;
		g_chair_left[i] = osGetTime();
	} else if (rise < 0 || (gear_now(e->id, &time) != rise &&
				osGetTime() - g_chair_left[i] > RISE_WAIT_MS)) {
		g_chair_n[i] = 0;
	}
	if (g_chair_n[i]) {
		g_chair[i] = CHAIR_ID(e->id);
		gear_set_mount(g_chair[i], CHAIR_FIRST + g_chair_n[i] - 1, at,
			       yaw, GEAR_IDLE, 1.0f, 1.0f);
		return;
	}
	if (g_chair[i])
		gear_remove(g_chair[i]);
	g_chair[i] = 0;
}

/*
 * Entity i's rod while it fishes, else none: in the motion the angler
 * plays now, as far into it, so a cast it plays once starts with it.
 * While the angler stands in the idle for a motion still read, the rod
 * holds the wanted motion's pose.
 */
static void fish_rod(int i, const struct xi_entity *e, const float at[3],
		     float yaw, int motion)
{
	int rod = e->look[8] & 0xfff, slot;
	float time = 0.0f;
	int now = gear_now(e->id, &time);

	/* fishing's end and a ranged aim play to their last frame and stay */
	gear_hold_end(e->id, g_aiming[i] || (fishing(e->status) &&
					     (motion == GEAR_FISH_DONE ||
					      motion == GEAR_FISH_BROKEN)));
	slot = rod_slot(now);
	/* the angler stands in the idle while its motion is read */
	if (slot < 0) {
		slot = rod_slot(motion);
		now = -1;
	}
	if (fishing(e->status) && rod && slot >= 0 && e->race >= 1 &&
	    e->race < ARRAY_SIZE(g_rod_group)) {
		g_rod[i] = ROD_ID(e->id);
		gear_set_mount(g_rod[i],
			       ROD_FIRST + ROD_BLOCK * g_rod_group[e->race] +
				       rod,
			       at, yaw, slot, 1.0f, 1.0f);
		if (now >= 0)
			gear_time(g_rod[i], time);
		return;
	}
	if (g_rod[i])
		gear_remove(g_rod[i]);
	g_rod[i] = 0;
}

static void counts_keep(void);

/* the party's members as the server lists them, logged as they change */
static void log_members(void)
{
	static u32 was;
	u32 sum = (u32)g_zone.nmembers;

	for (int i = 0; i < g_zone.nmembers; ++i) {
		const struct xi_member *p = &g_zone.member[i];

		sum = sum * 31 + p->id;
		sum = sum * 31 +
		      (u32)(p->index | p->party << 16 | p->zone << 18);
	}
	if (sum == was)
		return;
	was = sum;
	log_line("party: %d members\n", g_zone.nmembers);
	for (int i = 0; i < g_zone.nmembers; ++i) {
		const struct xi_member *p = &g_zone.member[i];

		log_line("  %08lx %-15s index %u zone %u party %d%s\n",
			 (unsigned long)p->id, p->name, p->index, p->zone,
			 p->party, p->leader ? " leader" : "");
	}
}

static void net_frame(float dt)
{
	u64 tick = svcGetSystemTick(), was;

	memset(g_net_part, 0, sizeof(g_net_part));
	if (!xi_zone_poll(&g_zone, 0)) {
		on_tab(TAB_MAIN);
		printf("\x1b[18;0Hnetwork: %s\x1b[K\n", g_zone.err);
		on_tab(TAB_DEBUG);
		log_line("network: %s\n", g_zone.err);
		counts_keep();
		g_net = 0;
		g_leave = g_zone.logged_out;
		if (!g_leave)
			lost(g_zone.err);
		return;
	}
	log_members();
	/* a new zone: our character placed again, and the others logged */
	/* put somewhere in the zone: our character placed again there */
	if (g_zone.moved != g_moved) {
		g_moved = g_zone.moved;
		g_placed = 0;
		g_in_line = 1;
	}
	if (g_zone.changes != g_changes) {
		u32 ip = g_zone.ip;

		log_line("zone change %lu: to %lu.%lu.%lu.%lu:%u\n",
			 g_zone.changes, ip >> 24, (ip >> 16) & 255,
			 (ip >> 8) & 255, ip & 255, g_zone.port);
		log_counts(&g_zone);
		g_changes = g_zone.changes;
		g_placed = 0;
		g_walking = 0;
		memset(g_logged, 0, sizeof(g_logged));
		memset(g_status, 0, sizeof(g_status));
		memset(g_cast_until, 0, sizeof(g_cast_until));
		g_foe = 0;
		g_target = -1;
		g_engaged = 0;
		/* arrived: in a line there, it is not taken until left */
		g_in_line = 1;
	}
	/* until the zone answers: what comes, and what our key opens */
	if (!g_zone.logged_in && osGetTime() - g_waited >= 2000) {
		g_waited = osGetTime();
		log_line(
			"waiting: %lu in, %lu bad (last %lu B, top %lu B), %lu out\n",
			g_zone.received, g_zone.unreadable,
			(unsigned long)g_zone.unreadable_size,
			(unsigned long)g_zone.largest_read, g_zone.not_sent);
	}
	if (g_zone.logged_in &&
	    ((int)g_zone.zone != g_pack_zone || g_zone.mog_room != g_pack_room))
		zone_pack(g_zone.zone, g_zone.mog_room);
	else if (g_pack_again && !g_event_area && !g_room_in &&
		 osGetTime() >= g_pack_again)
		pack_again();
	/* the camera to our character once, when the server first says where */
	if (!g_placed && g_zone.logged_in) {
		/*
		 * standing on the ground, which the server is told with our
		 * next place, as the game does
		 */
		g_me[0] = g_zone.pos[0];
		g_me[1] = ground(g_zone.pos[0], g_zone.pos[1], g_zone.pos[2]);
		g_me[2] = g_zone.pos[2];
		g_me_yaw = g_zone.yaw;
		if (g_zone.speed) {
			g_me_speed = g_zone.speed;
			g_me_speed_base = g_zone.speed_base;
		}
		memcpy(g_zone.pos, g_me, sizeof(g_me));
		to_self();
		g_placed = 1;
		g_unsettled = 1;
		log_line("we are %u, status %u, hp %u%%\n", g_zone.self_index,
			 g_zone.status, g_zone.hpp);
		/* once a zone, not when the server moves us (0x05B, 0x065) */
		{
			static u32 said = ~0u;
			const char *area = name_in(&g_zone_names, g_zone.zone);
			char line[64];

			if (strcmp(area, "?") && said != g_zone.changes) {
				said = g_zone.changes;
				snprintf(line, sizeof(line), "Entering %s.",
					 area);
				chat_line(0, line);
			}
		}
		g_walking = 1;
	}
	/*
	 * A place above the floor (a trip's, a warp's) is settled onto it as
	 * soon as the collision is read. Walking takes no step this large.
	 */
	if (g_unsettled && g_placed && col_ready() &&
	    (int)g_zone.zone == g_pack_zone) {
		float was_y = g_me[1];

		g_me[1] = ground(g_me[0], g_me[1], g_me[2]);
		g_zone.pos[1] = g_me[1];
		g_unsettled = 0;
		log_line("settled %.1f to %.1f\n", was_y, g_me[1]);
	}
	was = tick;
	tick = svcGetSystemTick();
	g_net_part[0] = tick - was;
	g_players = g_dressed = g_modelled = g_models_drawn = 0;
	/* a scene's actors are near its camera, not near us */
	gear_focus(g_event_area ? g_pos : g_me);
	/*
	 * Ours first, then the rest in order: short of memory, the first
	 * asked get the room for a new character, and ours must not wait
	 * behind a town's crowd.
	 */
	for (int n = 0; n < XI_ENTITIES; ++n) {
		int self = g_zone.self_index < XI_ENTITIES ? g_zone.self_index :
							     0;
		int i = !n ? self : n <= self ? n - 1 : n;
		const struct xi_entity *e = &g_zone.entity[i];
		/* players, dressed NPCs (children too) and models: gear.c's */
		int body = gear_body(e->race);
		int dressed = (e->kind == XI_PLAYER || e->kind == XI_DRESSED) &&
			      body;
		/*
		 * a stand-in model is not drawn, though one with a recorded
		 * effect (a home point's crystal) is placed, for the effect
		 */
		int model = e->kind == XI_MODEL && e->model;
		int stand_in = model && !gear_model_shown(e->model);
		/* a scene elsewhere shows only us and its own actors */
		int here = e->seen && (!e->hidden || event_shown(e->id)) &&
			   (!g_event_area || e->id == g_login.character ||
			    scene_placed(i)) &&
			   (dressed ||
			    (model && (!stand_in || world_fx(e->model))));
		/*
		 * the server does not say we fight in our own updates: we
		 * know, from what we sent
		 */
		u8 status = e->id == g_login.character && g_engaged &&
					    e->status != 2 && e->status != 3 ?
				    1 :
				    e->status;
		int motion = GEAR_IDLE, ok;
		int dead = status == 2 || status == 3;
		int ours = e->id == g_login.character;
		int run = status == 1 ? GEAR_BATTLE_RUN : GEAR_RUN;
		int log = e->seen && e->id != g_logged[i];

		if (log) {
			g_logged[i] = e->id;
			log_line(
				"%u: %08lx kind %u model %u race %u hide %u status %u %.1f %.1f %.1f %s\n",
				i, e->id, e->kind, e->model, e->race, e->hidden,
				e->status, e->pos[0], e->pos[1], e->pos[2],
				name_of(e->id));
		}
		if (e->seen && !e->hidden && e->kind == XI_DRESSED)
			++g_dressed;
		else if (e->seen && !e->hidden && e->kind == XI_MODEL)
			++g_modelled;
		if (e->kind == XI_OTHER && !log &&
		    e->status != g_other_status[i])
			log_line("%u: %s: status %u to %u\n", i, name_of(e->id),
				 g_other_status[i], e->status);
		g_other_status[i] = e->status;

		if (!here || !dressed ||
		    (status != ON_CHOCOBO && status != ON_MOUNT))
			unride(i);
		if ((!here || !dressed) && g_rod[i]) {
			gear_remove(g_rod[i]);
			g_rod[i] = 0;
		}
		if ((!here || !dressed) && g_chair[i]) {
			gear_remove(g_chair[i]);
			g_chair[i] = 0;
			g_chair_n[i] = 0;
		}
		if (!here || !dressed)
			g_aiming[i] = 0;
		if (!here) {
			if (g_player[i]) {
				gear_remove(g_player[i]);
				log_line(
					"%u: gone: seen %u hide %u kind %u model %u, %lu KB heap free\n",
					i, e->seen, e->hidden, e->kind,
					e->model, heap_free_kb());
			}
			g_player[i] = 0;
			g_shown_ok[i] = 0;
			g_still[i] = STILL;
			g_status[i] = 0;
			continue;
		}
		/* standing in battle, or dead: dying first, once */
		if (dead)
			motion = GEAR_DEAD;
		else if (status == SYNTHESIZING)
			motion = GEAR_SYNTH;
		else if (fishing(status))
			motion = fish_held(status);
		else if (status == RESTING && ours &&
			 osGetTime() - g_stood_ms < STAND_WAIT_MS)
			motion = GEAR_IDLE;
		/* resting and logging out share a motion; /sit has its own */
		else if (status == RESTING)
			motion = GEAR_LOGOUT;
		else if (status == SITTING)
			motion = GEAR_REST;
		/* a chair's, /sit's on data made before chairs */
		else if (IN_CHAIR(status))
			motion = gear_named("ci1") >= 0 ? gear_named("ci1") :
							  GEAR_REST;
		else if (g_cast_until[i] > osGetTime())
			motion = GEAR_CAST;
		else if (status == 1)
			motion = GEAR_BATTLE;
		/* our own character where we walk it, not the server's word */
		if (g_walking && e->id == g_login.character) {
			if (e->speed) {
				g_me_speed = e->speed;
				g_me_speed_base = e->speed_base;
			}
			int m = g_me_moving ? run : motion;
			float rate = g_me_moving ?
					     motion_rate(g_me_speed,
							 g_me_speed_base) :
					     1.0f;

			ok = (status == ON_CHOCOBO || status == ON_MOUNT) &&
			     ride(i, e, g_me, g_me_yaw, m, rate);
			if (!ok)
				ok = gear_set(e->id, body, e->look, g_me,
					      g_me_yaw, m, rate);
			fish_rod(i, e, g_me, g_me_yaw, m);
			sit_chair(i, e, g_me, g_me_yaw);
		} else {
			float rate = 1.0f;

			turn(i, e->yaw, !g_shown_ok[i], dt);
			if (glide(i, e))
				g_still[i] = 0.0f;
			else
				g_still[i] += dt;
			if (g_still[i] < STILL && !dead)
				motion = walk_motion(g_pace[i], e->speed_base,
						     run, &rate);

			ok = dressed &&
					     (status == ON_CHOCOBO ||
					      status == ON_MOUNT) &&
					     ride(i, e, g_shown[i],
						  g_shown_yaw[i], motion,
						  rate) ?
				     1 :
			     dressed ?
				     gear_set(e->id, body, e->look, g_shown[i],
					      g_shown_yaw[i], motion, rate) :
			     world_fx(e->model) ?
				     1 :
				     gear_set_model(e->id, e->model, g_shown[i],
						    g_shown_yaw[i], motion,
						    rate);
			if (dressed) {
				fish_rod(i, e, g_shown[i], g_shown_yaw[i],
					 motion);
				sit_chair(i, e, g_shown[i], g_shown_yaw[i]);
			}
		}
		if (log)
			log_line("%u: %s, %lu KB linear free\n", i,
				 ok ? "drawn" : "not made",
				 (unsigned long)(linearSpaceFree() / 1024));
		/* one drawn before and not now, or its model changed: once */
		if (!log && g_player[i] == e->id &&
		    (!ok || e->model != g_model_was[i]) && !g_unmade[i]) {
			g_unmade[i] = 1;
			log_line(
				"%u: %s: kind %u model %u (was %u) motion %d, %lu KB heap, %lu KB linear free\n",
				i, ok ? "model changed" : "not drawn now",
				e->kind, e->model, g_model_was[i], motion,
				heap_free_kb(),
				(unsigned long)(linearSpaceFree() / 1024));
		}
		if (ok && e->arriving) {
			g_zone.entity[i].arriving = 0;
			effect_on(ARRIVAL_RFX, e->id, e->id, 0);
		}
		if (log || ok)
			g_model_was[i] = e->model;
		if (log)
			g_unmade[i] = 0;
		/* dying, drawing the weapon to fight, sheathing it after */
		if (ok && g_player[i] == e->id && status != g_status[i]) {
			if (dead && g_status[i] != 2 && g_status[i] != 3) {
				gear_play(e->id, GEAR_DIE);
				monster_heard(e->id, MONSTER_DIES);
			} else if (status == SYNTHESIZING) {
				gear_play(e->id, GEAR_SYNTH_START);
			} else if (g_status[i] == SYNTHESIZING) {
				gear_play(e->id, GEAR_SYNTH_END);
			} else if (fishing(status) && fish_once(status) >= 0) {
				gear_play(e->id, fish_once(status));
			} else if (status == RESTING) {
				gear_play(e->id, GEAR_LOGOUT_START);
			} else if (status == SITTING) {
				gear_play(e->id, GEAR_REST_START);
			} else if (g_status[i] == RESTING) {
				/* ours stood up already, as we moved */
				if (!ours ||
				    osGetTime() - g_stood_ms > STAND_WAIT_MS)
					gear_play(e->id, GEAR_LOGOUT_END);
			} else if (g_status[i] == SITTING) {
				gear_play(e->id, GEAR_REST_END);
			} else if (IN_CHAIR(status) && !IN_CHAIR(g_status[i])) {
				gear_play(e->id, gear_named("ci0"));
			} else if (IN_CHAIR(g_status[i]) && !IN_CHAIR(status)) {
				gear_play(e->id, gear_named("ci2"));
			} else if (status == 1 && !g_status[i]) {
				gear_play(e->id, GEAR_DRAW);
				if (e->id == g_login.character)
					melee_ahead(e);
			} else if (!status && g_status[i] == 1) {
				gear_play(e->id, GEAR_SHEATHE);
			}
		}
		if (ok && status != g_status[i])
			log_line("%u: status %u to %u, hp %u%%, motion %d\n", i,
				 g_status[i], status, e->hpp, motion);
		g_status[i] = status;
		if (ok) {
			g_player[i] = e->id;
			if (stand_in)
				gear_hide(e->id, 1);
			if (dressed)
				++g_players;
			else
				++g_models_drawn;
		}
	}
	was = tick;
	tick = svcGetSystemTick();
	g_net_part[1] = tick - was;
	if (g_placed && g_walking && !g_logout_ms) {
		check_lines();
		check_submap();
	}
	logchan_set(LOG_BATTLE);
	battle();
	was = tick;
	tick = svcGetSystemTick();
	g_net_part[2] = tick - was;
	basic_messages();
	logchan_set(LOG_SYSTEM);
	emotes();
	notices_poll(&g_zone, name_of);
	events();
	run_event();
	talks();
	chr_watch();
	shops();
	mog_menu();
	music();
	chats();
	trades();
	/* a join request's answer before the invite it brings */
	pf_news();
	invites();
	res_offers();
	pool_news();
	fish_game();
	inspects();
	bazaar_news();
	dbox_news();
	scan_news();
	ls_news();
	black_news();
	xifo_tick();
	bazaar_sales();
	mog_watch();
	g_net_part[3] = svcGetSystemTick() - tick;
}

static void gear_crowd(void)
{
	FILE *f;
	char line[256];
	u32 id = 0, n = 0, kinds = 0;

	f = fopen("sdmc:/3ds/xinet/crowd.txt", "r");
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		unsigned int race, look[9];
		u16 w[9];
		float at[3], yaw;

		if (sscanf(line, "%u %u %u %u %u %u %u %u %u %u %f %f %f %f",
			   &race, &look[0], &look[1], &look[2], &look[3],
			   &look[4], &look[5], &look[6], &look[7], &look[8],
			   &at[0], &at[1], &at[2], &yaw) != 14)
			continue;
		for (int k = 0; k < 9; ++k)
			w[k] = (u16)look[k];
		gear_set(++id, (int)race, w, at, yaw, GEAR_IDLE, 1.0f);
	}
	fclose(f);
	gear_counts(&n, &kinds);
	printf("gear crowd: %lu characters, %lu kinds\n", n, kinds);
}

/*
 * A server on a private network: ours, the static server
 * (tools/replay/staticserver.py), which takes !zone. To a public one the
 * line would be said aloud.
 */
static int local_server(void)
{
	u32 ip = g_login.server.ip;

	return ip >> 24 == 10 || ip >> 24 == 127 || ip >> 16 == 0xc0a8 ||
	       ip >> 20 == 0xac1;
}

/* the static server's !zone, for a zone number typed on the keyboard */
/*
 * The keyboard's touch goes on after it shuts (its OK is over the Debug
 * tab): touches wait until that one is let go
 */
static int g_touch_held;

static void ask_zone(void)
{
	SwkbdState kb;
	char text[8], line[24];

	if (!g_net || !local_server())
		return;
	swkbdInit(&kb, SWKBD_TYPE_NUMPAD, 2, 3);
	swkbdSetHintText(&kb, "zone number");
	g_touch_held = 1;
	if (swkbdInputText(&kb, text, sizeof(text)) != SWKBD_BUTTON_CONFIRM ||
	    !text[0])
		return;
	snprintf(line, sizeof(line), "!zone %s", text);
	xi_zone_say(&g_zone, 0, line);
	log_line("asked for zone %s\n", text);
}

/* a line of chat said, from the keyboard (the game's Soft Keyboard) */
/* the chat keyboard: 0 flick keys at the log's right, 1 QWERTY across it */
static int g_kb_full;
static int tab_page(int tab);

/* a tell's player, set by the target menu's Chat till it is sent */
static char g_tell_to[16];

/*
 * Where R's line goes, chosen on the Chat tab (chat_mode_next): the
 * game's chat kinds, a tell going to g_tell_name
 */
static const u8 g_chat_modes[] = { 0, 1, 26, 4, 5, 27, 3 };
#define CHAT_MODES ((int)sizeof(g_chat_modes))
static int g_chat_mode;
static char g_tell_name[16];

static int say_kind(void)
{
	int kind = g_chat_modes[g_chat_mode];

	if (g_tell_to[0])
		return 3;
	return kind == 3 && !g_tell_name[0] ? 0 : kind;
}

static const char *say_name(int kind)
{
	return kind == 3  ? (g_tell_to[0] ? g_tell_to : g_tell_name) :
	       kind == 1  ? "shout" :
	       kind == 26 ? "yell" :
	       kind == 4  ? "party" :
	       kind == 5  ? "linkshell" :
	       kind == 27 ? "linkshell 2" :
			    "say";
}

static u32 macro_line(const char *text);

static void say_to(int kind, const char *text)
{
	char line[160];

	/* a command typed, as the game takes one: done as a macro's line */
	if (text[0] == '/') {
		macro_line(text);
		return;
	}

	/* a tell as the game shows ours: ">>Name : text" */
	if (kind == 3) {
		const char *to = g_tell_to[0] ? g_tell_to : g_tell_name;

		xi_zone_tell(&g_zone, to, text);
		snprintf(line, sizeof(line), ">>%s : %s", to, text);
		chat_line(3, line);
		g_tell_to[0] = 0;
		return;
	}
	xi_zone_say(&g_zone, kind, text);
	/* the server does not send our own lines back */
	snprintf(line, sizeof(line), "%s%s: %s",
		 kind == 1  ? "(shout) " :
		 kind == 26 ? "(yell) " :
		 kind == 4  ? "(party) " :
		 kind == 5  ? "(ls) " :
		 kind == 27 ? "(ls2) " :
			      "",
		 name_of(g_login.character), text);
	chat_line((u8)kind, line);
}

static void say_line(void);

/* the target menu's Chat: a tell to the player, on our keyboard */
static void tell(int i)
{
	snprintf(g_tell_to, sizeof(g_tell_to), "%s",
		 name_of(g_zone.entity[i].id));
	say_line();
}

static void say_line(void)
{
	SwkbdState kb;
	char text[100], line[160];
	int kind = say_kind();

	/* our own keyboard, the game going on; the system's without ui.pak */
	if (g_ui && tab_page(g_tab)) {
		kb_open(g_kb_full);
		g_tab_dirty = 1;
		return;
	}
	swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, sizeof(text) - 1);
	swkbdSetHintText(&kb, say_name(kind));
	g_touch_held = 1;
	if (swkbdInputText(&kb, text, sizeof(text)) == SWKBD_BUTTON_CONFIRM &&
	    text[0])
		say_to(kind, text);
	(void)line;
}

/*
 * The main menu (X, the game's Main Menu), over the whole bottom screen:
 * its first page, then our status, the inventory, what we wear. While it
 * shows, the other text goes to the console no screen shows, as for the
 * map. Each page keeps where its cursor was.
 */
enum {
	MAIN_SHUT,
	MAIN_TOP,
	MAIN_STATUS,
	MAIN_ITEMS,
	MAIN_WORN,
	MAIN_PICK, /* what to wear in a slot */
	MAIN_QUESTS, /* the quest log's areas */
	MAIN_MISSIONS, /* the mission log's stories */
	MAIN_LOG, /* an area's quests, a story's missions or the key items */
	MAIN_LOG_TEXT, /* what the log says of one */
	MAIN_REGIONS, /* Region Info: who holds each region */
	MAIN_INFO_TEXT, /* a page of text: a region's, the time */
	MAIN_STATUS_MENU, /* Status's pages */
	MAIN_STAT_ROWS, /* one of them: levels, skills, currencies... */
	MAIN_SYNTH, /* Synthesis: a crystal and what goes in */
	MAIN_EMOTE, /* Emotes, each sent at the target */
	MAIN_CONFIG, /* our own settings */
	MAIN_PARTY, /* Party: the party flag, leaving */
	MAIN_HOTBAR, /* the cross hotbar's bars, macros and presets */
	MAIN_MACRO, /* one macro's name and lines */
	MAIN_LIB_JOB, /* the macro library: a job's macros */
	MAIN_LIB_TEXT, /* one library macro, to read */
	MAIN_LIB_TYPES, /* the library's Commands: their types */
	MAIN_LINE, /* a macro's line made from lists */
	MAIN_SCAN, /* Widescan: what is around us; A tracks one */
	MAIN_BAZAAR, /* our bazaar's prices, set item by item */
	MAIN_SETS, /* equipment sets: wear one, keep what we wear, lockstyle */
	MAIN_SEA, /* the players /sea found; A tells one */
	MAIN_MOUNTS, /* the mounts we know; A calls one */
	MAIN_BLACK, /* our blacklist; A takes one off */
	MAIN_PF, /* CatsEyeXI's Party Finder: its listings */
	MAIN_PF_REG, /* registering in it */
	MAIN_XSQUAD, /* Forever Offline's: the squad, from the server's panel */
	MAIN_XMATE, /* one squad mate */
	MAIN_XCAMP, /* the camp and who pulls */
	MAIN_XHELP, /* !help's topics */
	MAIN_XCOOP, /* hosting friends' visits */
	MAIN_XQR, /* the invite, as a QR code */
	MAIN_XGSETS, /* a mate's Gambits: its Rule Sets */
	MAIN_XGRULES, /* one Rule Set's rules, in their order */
	MAIN_XGEDIT, /* one rule: its target, conditions and action */
	MAIN_XGPICK, /* a list to pick one of the rule's parts from */
	MAIN_XTEXT, /* one topic's lines */
	/* Chronicle's pages last: they are told apart by >= MAIN_CHR_HOME */
	MAIN_CHR_HOME, /* Chronicle's: a tab's areas, what is under way */
	MAIN_CHR_AREA, /* an area's entries */
	MAIN_CHR_GUIDE, /* an entry's guide */
	MAIN_CHR_LINKS, /* the quests and missions its page links to */
	MAIN_ROE_SUBS, /* Records: a category's sub-categories */
	MAIN_ROE_OBJS, /* a sub-category's objectives */
	MAINS
};
#define MAIN_ROWS 24
static int g_main_at, g_main_top;
static int g_page_at[MAINS], g_page_top[MAINS];

/*
 * With ui.pak the first page is our own, in the game's art (ui.c): a
 * button for each page it opens, two to a row, for the D-pad or a touch.
 * Without it, a list of text.
 */
enum {
	CMD_STATUS,
	CMD_EQUIPMENT,
	CMD_ITEMS,
	CMD_MAGIC,
	CMD_ABILITIES,
	CMD_HOTBAR,
	CMD_PARTY,
	CMD_LINKSHELL,
	CMD_MAP,
	CMD_QUESTS,
	CMD_MISSIONS,
	CMD_KEY_ITEMS,
	CMD_REGION_INFO,
	CMD_TIME,
	CMD_SYNTHESIS,
	CMD_EMOTES,
	CMD_TRADE,
	CMD_CONFIG,
	CMD_WIDESCAN, /* the last ones, as the tabs keep buttons' numbers */
	CMD_BAZAAR,
	CMD_PHOTO,
	CMD_XIFO, /* only on XI: Forever Offline: its page of buttons */
	CMD_XSQUAD, /* that page's */
	CMD_XCAMP,
	CMD_XHELP,
	CMD_XCOOP,
	CMDS
};
static void photo_begin(void);
static const char *const g_cmd_name[CMDS] = {
	"Status",      "Equipment",	  "Items",     "Magic",
	"Abilities",   "Hotbar",	  "Party",     "Linkshell",
	"Map",	       "Quests",	  "Missions",  "Key Items",
	"Region Info", "Current Time",	  "Synthesis", "Emotes",
	"Trade",       "Config",	  "Widescan",  "Bazaar",
	"Photo Mode",  "Forever Offline", "Squad",     "Camp",
	"Help",	       "Co-op",
};
#define CMD_COLS 2
/*
 * The Main Menu's pages, L and R between them: the game's buttons, and
 * on XI: Forever Offline its own. g_cmd is the button picked, as a CMD_
 * number, which the tabs keep too.
 */
#define CMD_PAGES 2
static int g_cmd_page;

/* the buttons on the page shown */
static int cmd_count(void)
{
	return g_cmd_page  ? CMDS - CMD_XSQUAD :
	       xifo_game() ? CMD_XIFO + 1 :
			     CMD_XIFO;
}

/* the button at place i of the page shown */
static int cmd_id(int i)
{
	return g_cmd_page ? CMD_XSQUAD + i : i;
}

/* where button cmd is on the page shown, 0 when it is on another */
static int cmd_place_of(int cmd)
{
	int i = g_cmd_page ? cmd - CMD_XSQUAD : cmd;

	return i >= 0 && i < cmd_count() ? i : 0;
}
#define CMD_X 10
#define CMD_Y 26
#define CMD_W 146
#define CMD_H 16
#define CMD_STEP_X 154
#define CMD_STEP_Y 17
static int g_cmd;
static void open_list(int magic);
static void main_trade(void);
static void page_hotbar(void);
static void hotbar_pad(u32 down);
static int hotbar_rows(void);
static void lib_touch(int px, int py);
static int lb_rows(void);
static void lb_row(int k, struct row *r);

static int hotbar_page(int page)
{
	return page >= MAIN_HOTBAR && page <= MAIN_LINE;
}
static void page_party(void);
static void party_pad(u32 down);
static int party_rows(void);
static void party_command(int what, int i);

static void page_enter(int page)
{
	g_main = page;
	g_main_at = g_page_at[page];
	g_main_top = g_page_top[page];
}

static void page_leave(void)
{
	g_page_at[g_main] = g_main_at;
	g_page_top[g_main] = g_main_top;
}

static const char *const g_jobs[] = {
	"",    "WAR", "MNK", "WHM", "BLM", "RDM", "THF", "PLD",
	"DRK", "BST", "BRD", "RNG", "SAM", "NIN", "DRG", "SMN",
	"BLU", "COR", "PUP", "DNC", "SCH", "GEO", "RUN",
};

static const char *job_name(u8 job)
{
	return job < ARRAY_SIZE(g_jobs) ? g_jobs[job] : "?";
}

/* the inventory's slots that hold an item, the first (gil) left out */
static int inventory(u8 *slots)
{
	int n = 0;

	for (int i = 1; i < XI_BAG_SLOTS; ++i)
		if (g_zone.bag[0][i].id)
			slots[n++] = (u8)i;
	return n;
}

static int worn_slot(int bag, int slot)
{
	for (int k = 0; k < 16; ++k)
		if (g_zone.worn[k].slot && g_zone.worn[k].bag == bag &&
		    g_zone.worn[k].slot == slot)
			return 1;
	return 0;
}

static void main_status(void)
{
	static const char *const stat[7] = { "STR", "DEX", "VIT", "AGI",
					     "INT", "MND", "CHR" };
	const struct xi_stats *s = &g_zone.stats;
	long hp = g_zone.hp ? (long)g_zone.hp :
			      (long)s->hp_max * g_zone.hpp / 100;

	printf("Status\n\n");
	printf("%s %u / %s %u\n\n", job_name(s->job), s->level,
	       job_name(s->sub_job), s->sub_level);
	printf("HP %ld / %ld\nMP %ld\nTP %lu\n\n", hp, (long)s->hp_max,
	       (long)s->mp_max, (unsigned long)g_zone.tp);
	for (int i = 0; i < 7; ++i)
		printf("%s %4u %+d\n", stat[i], s->base[i], s->bonus[i]);
	printf("\nAttack %d  Defence %d\n", s->attack, s->defence);
	printf("Gil %lu\n", (unsigned long)g_zone.bag[0][0].count);
}

static void main_items(void)
{
	u8 slots[XI_BAG_SLOTS];
	int n = inventory(slots);

	printf("Items %d/80\n\n", n);
	for (int r = 0; r < MAIN_ROWS && g_main_top + r < n; ++r) {
		const struct xi_item *it =
			&g_zone.bag[0][slots[g_main_top + r]];

		printf("%c%c%.30s", g_main_top + r == g_main_at ? '>' : ' ',
		       worn_slot(0, slots[g_main_top + r]) ? '*' : ' ',
		       item_name(it->id));
		if (it->count > 1)
			printf(" x%lu", (unsigned long)it->count);
		printf("\n");
	}
}

static const char *const g_slot_name[16] = {
	"Main", "Sub",	"Range", "Ammo", "Head", "Body", "Hands", "Legs",
	"Feet", "Neck", "Waist", "Ear",	 "Ear",	 "Ring", "Ring",  "Back",
};

static void main_worn(void)
{
	printf("Equipment\n\n");
	for (int k = 0; k < 16; ++k) {
		const struct xi_worn *w = &g_zone.worn[k];
		const struct xi_item *it =
			w->slot && w->bag < XI_BAGS && w->slot < XI_BAG_SLOTS ?
				&g_zone.bag[w->bag][w->slot] :
				NULL;

		printf("%-6s %.32s\n", g_slot_name[k],
		       it && it->id ? item_name(it->id) : "-");
	}
}

static void cmd_place(int i, int *x, int *y)
{
	*x = CMD_X + (i % CMD_COLS) * CMD_STEP_X;
	*y = CMD_Y + (i / CMD_COLS) * CMD_STEP_Y;
}

/* our jobs and levels ("WAR75/NIN37"), or "" before the server says */
static void jobs_text(char *out, size_t size)
{
	const struct xi_stats *s = &g_zone.stats;

	out[0] = 0;
	if (s->level)
		snprintf(out, size, "%s%u/%s%u", job_name(s->job), s->level,
			 job_name(s->sub_job), s->sub_level);
}

static const char *tab_label(int slot);

/* the first page with ui.pak: our job and level over the buttons */
static void show_cmds(void)
{
	char jobs[32];

	jobs_text(jobs, sizeof(jobs));
	backdrop(g_cmd_page ? "Forever Offline" : "Main Menu", jobs);
	for (int i = 0; i < cmd_count(); ++i) {
		int x, y, on = cmd_id(i) == g_cmd;

		cmd_place(i, &x, &y);
		ui_frame(x, y, CMD_W, CMD_H, 1.0f, on);
		if (on)
			ui_fill(x + 3, y + 3, x + CMD_W - 3, y + CMD_H - 3,
				LIT);
		ui_print(x + 36, y + 2, g_cmd_name[cmd_id(i)],
			 on ? UI_GOLD : UI_WHITE);
		if (on)
			ui_hand(x + 32, y, CMD_H);
	}
	ui_print(12, 218,
		 keys_named(
			 xifo_game() ?
				 "A: open  L/R: page  Y: put on a tab" :
				 "A: open  B: close  Y or hold: put on a tab"),
		 UI_GREY);
	if (tabpick_is_open()) {
		const char *names[TAB_SLOTS];

		for (int i = 0; i < TAB_SLOTS; ++i)
			names[i] = tab_label(i);
		tabpick_draw(names);
	}
	ui_show(1);
}

/* our HP: the server's, else from its percent of the most */
static long our_hp(void)
{
	return g_zone.hp ? (long)g_zone.hp :
			   (long)g_zone.stats.hp_max * g_zone.hpp / 100;
}

#define HP_COLOUR 0xE8705AFFu
#define MP_COLOUR 0x70D068FFu
#define TP_COLOUR 0x78B0F0FFu
#define TP_MOST 3000

/* a gauge w wide at x, y, part of it full */
static void gauge(float x, float y, float w, float h, long part, long most,
		  u32 colour)
{
	float full = most > 0 ? w * (part > most ? most : part) / most : 0;

	ui_fill(x, y, x + w, y + h, 0x00000080u);
	if (full > 0)
		ui_fill(x, y, x + full, y + h, colour);
}

/* a label and its value at the right of a column, x to x + w */
static void labelled(float x, float y, float w, const char *label,
		     const char *value)
{
	ui_print(x, y, label, UI_GREY);
	ui_print(x + w - ui_print_width(value), y, value, UI_WHITE);
}

static void page_status(void)
{
	static const char *const stat[7] = { "STR", "DEX", "VIT", "AGI",
					     "INT", "MND", "CHR" };
	const struct xi_stats *s = &g_zone.stats;
	char jobs[32], v[32];

	jobs_text(jobs, sizeof(jobs));
	backdrop("Status", jobs);
	ui_frame(LIST_X, LIST_Y, LIST_W, 184, 1.0f, 1);
	snprintf(v, sizeof(v), "%ld/%ld", our_hp(), (long)s->hp_max);
	labelled(20, 40, 132, "HP", v);
	gauge(20, 58, 132, 4, our_hp(), s->hp_max, HP_COLOUR);
	snprintf(v, sizeof(v), "%ld/%ld", (long)g_zone.mp, (long)s->mp_max);
	labelled(20, 66, 132, "MP", v);
	gauge(20, 84, 132, 4, (long)g_zone.mp, s->mp_max, MP_COLOUR);
	snprintf(v, sizeof(v), "%lu", (unsigned long)g_zone.tp);
	labelled(20, 92, 132, "TP", v);
	gauge(20, 110, 132, 4, (long)g_zone.tp, TP_MOST, TP_COLOUR);
	snprintf(v, sizeof(v), "%d", s->attack);
	labelled(20, 126, 132, "Attack", v);
	snprintf(v, sizeof(v), "%d", s->defence);
	labelled(20, 148, 132, "Defence", v);
	snprintf(v, sizeof(v), "%lu", (unsigned long)g_zone.bag[0][0].count);
	labelled(20, 170, 132, "Gil", v);
	for (int i = 0; i < 7; ++i) {
		snprintf(v, sizeof(v), s->bonus[i] ? "%u%+d" : "%u", s->base[i],
			 s->bonus[i]);
		labelled(172, 40 + 22 * i, 128, stat[i], v);
	}
	ui_print(12, 218, "B: back  X: close", UI_GREY);
	ui_show(1);
}

#define WORN_COLOUR 0xA0D8FFFFu

static void item_row(int k, struct row *r)
{
	u8 slots[XI_BAG_SLOTS];
	const struct xi_item *it;

	inventory(slots);
	it = &g_zone.bag[0][slots[k]];
	snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
	r->icon = it->id;
	if (it->count > 1)
		snprintf(r->right, sizeof(r->right), "x%lu",
			 (unsigned long)it->count);
	if (worn_slot(0, slots[k]) || it->lock == XI_LOCK_LINKSHELL)
		r->colour = WORN_COLOUR;
}

/* the item asked to be thrown away (-1 none), and how many */
static int g_drop_slot = -1;
static u32 g_drop_count;

static void page_items(void)
{
	u8 slots[XI_BAG_SLOTS];
	int n = inventory(slots);
	char count[16], keys[80];

	snprintf(count, sizeof(count), "%d/%d", n,
		 g_zone.bag_size[0] ? g_zone.bag_size[0] - 1 : 80);
	if (g_drop_slot >= 0)
		snprintf(keys, sizeof(keys),
			 "Throw away %lu?  Left/Right: how many  A: yes  B: no",
			 (unsigned long)g_drop_count);
	else
		snprintf(keys, sizeof(keys), "%s",
			 "A: use  Y: on target  Right: drop  SELECT: sort");
	page_list("Items", count, n, g_main_at, g_main_top, item_row,
		  "No items.", keys);
}

u32 count_step(u32 count, int up);

/*
 * Right asks to throw an item away (0x028), as the shop asks a sale:
 * Left and Right how many, A throws them, B keeps them. There is no
 * getting them back. 1 when the press was the prompt's.
 */
static int item_drop_pad(u32 down, int slot)
{
	const struct xi_item *it;

	if (g_drop_slot < 0) {
		if (!(down & KEY_DRIGHT) || slot < 0)
			return 0;
		g_drop_slot = slot;
		g_drop_count = g_zone.bag[0][slot].count;
		return 1;
	}
	it = &g_zone.bag[0][g_drop_slot];
	if (down & KEY_DRIGHT && g_drop_count < it->count)
		g_drop_count += count_step(g_drop_count, 1);
	else if (down & KEY_DLEFT && g_drop_count > 1)
		g_drop_count -= count_step(g_drop_count, 0);
	if (g_drop_count > it->count)
		g_drop_count = it->count;
	if (down & KEY_A && it->id && g_drop_count) {
		xi_zone_drop(&g_zone, 0, (u8)g_drop_slot, g_drop_count);
		log_line("drop %u x%lu from slot %d\n", it->id,
			 (unsigned long)g_drop_count, g_drop_slot);
	}
	if (down & (KEY_A | KEY_B))
		g_drop_slot = -1;
	return 1;
}

/*
 * The game's grid of the 16 slots, by row: weapons, then head, neck and
 * ears, body, hands and rings, back, waist, legs and feet. g_main_at is
 * the slot (as g_slot_name), its cell where it shows.
 */
#define EQ_X 104
#define EQ_Y 32
#define EQ_W 52
#define EQ_H 44
static const u8 g_cell_slot[16] = {
	0, 1, 2, 3, 4, 9, 11, 12, 5, 6, 13, 14, 15, 10, 7, 8,
};

static int slot_cell(int slot)
{
	for (int c = 0; c < 16; ++c)
		if (g_cell_slot[c] == slot)
			return c;
	return 0;
}

/* the cell under a touch, or -1 */
static int worn_cell_at(int px, int py)
{
	int col = (px - EQ_X) / EQ_W, row = (py - EQ_Y) / EQ_H;

	if (px < EQ_X || py < EQ_Y || col > 3 || row > 3)
		return -1;
	return row * 4 + col;
}

/* the D-pad about the grid, round at its edges */
static void worn_move(u32 down)
{
	int c = slot_cell(g_main_at);

	if (down & KEY_DRIGHT)
		c = c / 4 * 4 + (c + 1) % 4;
	if (down & KEY_DLEFT)
		c = c / 4 * 4 + (c + 3) % 4;
	if (down & KEY_DDOWN)
		c = (c + 4) % 16;
	if (down & KEY_DUP)
		c = (c + 12) % 16;
	g_main_at = g_cell_slot[c];
}

static void page_worn(void)
{
	static const char *const stat[7] = { "STR", "DEX", "VIT", "AGI",
					     "INT", "MND", "CHR" };
	const struct xi_stats *s = &g_zone.stats;
	char jobs[32], v[32];

	jobs_text(jobs, sizeof(jobs));
	backdrop("Equipment", jobs);
	/* the stats, beside the grid */
	ui_frame(LIST_X, EQ_Y - 2, EQ_X - LIST_X - 4, 4 * EQ_H + 4, 1.0f, 1);
	snprintf(v, sizeof(v), "%ld", (long)s->hp_max);
	ui_print_small(14, EQ_Y + 4, "HP", UI_GREY);
	ui_print_small(EQ_X - 12 - ui_small_width(v), EQ_Y + 4, v, UI_WHITE);
	snprintf(v, sizeof(v), "%ld", (long)s->mp_max);
	ui_print_small(14, EQ_Y + 18, "MP", UI_GREY);
	ui_print_small(EQ_X - 12 - ui_small_width(v), EQ_Y + 18, v, UI_WHITE);
	for (int i = 0; i < 7; ++i) {
		float y = EQ_Y + 38 + 14 * i;

		snprintf(v, sizeof(v), s->bonus[i] ? "%u%+d" : "%u", s->base[i],
			 s->bonus[i]);
		ui_print_small(14, y, stat[i], UI_GREY);
		ui_print_small(EQ_X - 12 - ui_small_width(v), y, v, UI_WHITE);
	}
	/* the slots: each its name, and the name of what is worn there */
	for (int c = 0; c < 16; ++c) {
		int slot = g_cell_slot[c];
		float x = EQ_X + (c % 4) * EQ_W, y = EQ_Y + (c / 4) * EQ_H;
		const struct xi_worn *w = &g_zone.worn[slot];
		const struct xi_item *it =
			w->slot && w->bag < XI_BAGS && w->slot < XI_BAG_SLOTS ?
				&g_zone.bag[w->bag][w->slot] :
				NULL;
		char name[40];

		ui_fill(x + 1, y + 1, x + EQ_W - 1, y + EQ_H - 1,
			slot == g_main_at ? LIT : 0x10182890u);
		ui_print_small(x + 4, y + 3, g_slot_name[slot],
			       slot == g_main_at ? UI_GOLD : UI_GREY);
		if (it && it->id)
			item_icon(it->id, x + EQ_W - ICON_PX - 2, y + 2);
		snprintf(name, sizeof(name), "%s",
			 it && it->id ? item_name(it->id) : "");
		/* two lines of what is worn, cut where it will not fit */
		{
			char second[40] = "";
			size_t n = strlen(name);

			fit_small(name, sizeof(name), EQ_W - 6);
			if (strlen(name) < n && it && it->id) {
				snprintf(second, sizeof(second), "%s",
					 item_name(it->id) + strlen(name));
				fit_small(second, sizeof(second), EQ_W - 6);
			}
			ui_print_small(x + 3, y + 17, name, UI_WHITE);
			ui_print_small(x + 3, y + 29, second, UI_WHITE);
		}
	}
	snprintf(v, sizeof(v), "Gil %lu",
		 (unsigned long)g_zone.bag[0][0].count);
	ui_print_small(EQ_X + 4 * EQ_W - ui_small_width(v), EQ_Y + 4 * EQ_H + 6,
		       v, UI_WHITE);
	ui_print(12, 218, "A: change  Y: sets  B: back  X: close", UI_GREY);
	ui_show(1);
}

/*
 * The pieces we could wear in an equipment slot (Equipment's A): first
 * taking off what is there, then the gear in the inventory and the
 * wardrobes that the slot, our main job, level and race allow
 */
#define PICKS (5 * XI_BAG_SLOTS + 1)
#define PICK_REMOVE 0xff
static const u8 g_gear_bags[] = { 0, 8, 10, 11, 12 };
static struct {
	u8 bag, slot;
} g_pick[PICKS];
static int g_npick, g_pick_slot;

/* the equipment slot an item in a bag is worn in, or -1 */
static int worn_in(int bag, int slot)
{
	for (int k = 0; k < 16; ++k)
		if (g_zone.worn[k].slot && g_zone.worn[k].bag == bag &&
		    g_zone.worn[k].slot == slot)
			return k;
	return -1;
}

static void list_picks(void)
{
	g_npick = 0;
	g_pick[g_npick].bag = PICK_REMOVE;
	g_pick[g_npick++].slot = 0;
	for (u32 b = 0; b < ARRAY_SIZE(g_gear_bags); ++b)
		for (int i = 1; i < XI_BAG_SLOTS && g_npick < PICKS; ++i) {
			u8 bag = g_gear_bags[b];

			if (!g_zone.bag[bag][i].id ||
			    !fits_slot(g_zone.bag[bag][i].id, g_pick_slot))
				continue;
			g_pick[g_npick].bag = bag;
			g_pick[g_npick++].slot = (u8)i;
		}
}

/* what the picks were made of, to the log */
static void log_picks(void)
{
	const struct xi_stats *s = &g_zone.stats;
	int logged = 0;
	u8 race = g_zone.self_index < XI_ENTITIES ?
			  g_zone.entity[g_zone.self_index].race :
			  0;

	log_line(
		"picks for slot %d: job %u level %u race %u, %lu gear, %d picks\n",
		g_pick_slot, s->job, s->level, race, (unsigned long)g_ngear,
		g_npick - 1);
	for (u32 b = 0; b < ARRAY_SIZE(g_gear_bags); ++b)
		for (int i = 1; i < XI_BAG_SLOTS && logged < 24; ++i) {
			u16 id = g_zone.bag[g_gear_bags[b]][i].id, races = 0;
			u16 level = 0, slots;
			u32 jobs = 0;

			if (!id)
				continue;
			slots = gear_slots(id, &races, &level, &jobs);
			log_line(
				"  %u/%d: %u slots %x races %x level %u jobs %lx\n",
				g_gear_bags[b], i, id, slots, races, level,
				(unsigned long)jobs);
			++logged;
		}
}

static void pick_row(int k, struct row *r)
{
	int at;

	if (g_pick[k].bag == PICK_REMOVE) {
		snprintf(r->left, sizeof(r->left), "Remove");
		r->colour = UI_GREY;
		return;
	}
	at = worn_in(g_pick[k].bag, g_pick[k].slot);
	snprintf(r->left, sizeof(r->left), "%s",
		 item_name(g_zone.bag[g_pick[k].bag][g_pick[k].slot].id));
	r->icon = g_zone.bag[g_pick[k].bag][g_pick[k].slot].id;
	if (at == g_pick_slot) {
		snprintf(r->right, sizeof(r->right), "Now");
	} else if (at >= 0) {
		snprintf(r->right, sizeof(r->right), "%s", g_slot_name[at]);
		r->colour = WORN_COLOUR;
	} else if (g_pick[k].bag) {
		snprintf(r->right, sizeof(r->right), "Wardrobe");
	}
}

static void page_pick(void)
{
	const char *why = !g_ngear	      ? "No gear data (equip.bin)" :
			  !g_zone.stats.level ? "Job and level not known yet" :
						"Nothing else fits";

	list_picks();
	page_list(g_slot_name[g_pick_slot], g_npick > 1 ? "" : why, g_npick,
		  g_main_at, g_main_top, pick_row, "",
		  "A: wear  B: back  X: close");
}

/* the picks for the slot at the Equipment page's cursor, it on what is worn */
static void pick_enter(void)
{
	const struct xi_worn *w;

	page_leave();
	g_pick_slot = g_main_at;
	w = &g_zone.worn[g_pick_slot];
	g_main = MAIN_PICK;
	g_main_at = g_main_top = 0;
	list_picks();
	log_picks();
	for (int k = 1; k < g_npick && w->slot; ++k)
		if (g_pick[k].bag == w->bag && g_pick[k].slot == w->slot)
			g_main_at = k;
	list_move(0, g_npick, PAGE_ROWS, &g_main_at, &g_main_top);
}

/* the pick at the cursor worn, or what is there taken off, and back */
static void pick_wear(void)
{
	if (g_main_at < g_npick) {
		if (g_pick[g_main_at].bag == PICK_REMOVE)
			xi_zone_equip(&g_zone, 0, 0, g_pick_slot);
		else
			xi_zone_equip(&g_zone, g_pick[g_main_at].bag,
				      g_pick[g_main_at].slot, g_pick_slot);
		log_line("equip %d from %u/%u\n", g_pick_slot,
			 g_pick[g_main_at].bag, g_pick[g_main_at].slot);
	}
	page_enter(MAIN_WORN);
}

/*
 * Gear from the Items page: taken off if worn, else worn in the first
 * slot it fits, the empty one of a pair of ears or rings first. 0 when
 * it is not gear we can wear.
 */
/* a linkshell, its pearlsack or a pearl, which A wears or takes off */
static int is_linkshell(u16 id)
{
	return id >= 513 && id <= 515;
}

static int item_wear(int slot)
{
	u16 id = g_zone.bag[0][slot].id;
	int at = worn_in(0, slot), to = -1;

	if (is_linkshell(id)) {
		int worn = g_zone.bag[0][slot].lock == XI_LOCK_LINKSHELL;
		/*
		 * worn: off from the one it is in; else on as the first,
		 * or the second when the first is taken
		 */
		int which = g_zone.ls_slot[0] && g_zone.ls_slot[0] != slot;

		if (worn)
			which = g_zone.ls_slot[1] == slot;
		xi_zone_linkshell(&g_zone, slot, !worn, which + 1);
		log_line("linkshell %d slot %d %s\n", which + 1, slot,
			 worn ? "off" : "on");
		return 1;
	}

	if (at >= 0) {
		xi_zone_equip(&g_zone, 0, 0, at);
		return 1;
	}
	/* ears are slots 11 and 12, rings 13 and 14 */
	for (int k = 0; k < 16; ++k)
		if (we_can_wear(id, k) &&
		    (to < 0 || ((k == 12 || k == 14) && k == to + 1 &&
				g_zone.worn[to].slot && !g_zone.worn[k].slot)))
			to = k;
	if (to < 0)
		return 0;
	xi_zone_equip(&g_zone, 0, slot, to);
	log_line("equip %d from 0/%d\n", to, slot);
	return 1;
}

/*
 * Config: our own settings (the game's are the PC's), changed with the
 * D-pad's left and right or A, and kept in CONFIG_FILE as name=value
 * lines.
 */
#define CONFIG_FILE "sdmc:/3ds/xinet/xizone.cfg"
enum {
	CFG_FAR,
	CFG_CHAR_FAR,
	CFG_CHARS_FIRST,
	CFG_LOD,
	CFG_MUSIC,
	CFG_EFFECTS,
	CFG_CHARS,
	CFG_MAP_CLOSE,
	CFG_BATTLE_CAM,
	CFG_LOG_STYLE,
	CFG_KEYBOARD,
	CFG_WAY,
	CFG_FPS,
	CFG_TEST,
	CFG_SWAP_LR,
	CFG_INVERT_X,
	CFG_INVERT_Y,
	CFG_ZOOM,
	CFG_NPC_TEXT,
	CFG_PLAYER_TEXT,
	CFG_AFTER_LOGOUT,
	CFG_NAME_SIZE,
	CFG_CHAR_SHADE,
	CFG_SHADOWS,
	CFG_GLOWS,
	CFG_AREA_SHADE,
	CFG_NAMES, /* a row for each of the NAMES_ groups */
	CFG_NAMES_END = CFG_NAMES + NAME_GROUPS,
	/* a row for each of the Main log's channels (logchan.h) */
	CFG_LOG,
	CFG_DEBUG = CFG_LOG + LOG_CHANNELS,
	CONFIGS
};
static const char *const cfg_label[CONFIGS] = {
	"Draw distance",
	"Character distance",
	"Characters first",
	"Far model detail",
	"Music volume",
	"Effects volume",
	"Characters",
	"Map",
	"Battle camera",
	"Log style",
	"Keyboard",
	"Wayfinder",
	"Frame rate",
	"Performance test",
	"Swap L/R and ZL/ZR",
	"Invert camera X",
	"Invert camera Y",
	"Camera zoom",
	"NPC text moves on",
	"Player text moves on",
	"After logout",
	"Name size",
	"Character shading",
	"Shadows",
	"Lamp glows",
	"Area shading",
	[CFG_DEBUG] = "Debug log",
};

static const char *const shadow_name[SHADOWS_MODES] = { "Off", "Round",
						       "Mixed" };

/*
 * Config's first page is its sections. A section's rows are CFG_ rows;
 * the Log section's are worked out (cfg_at()), as the channels are many.
 */
enum {
	SEC_DISPLAY,
	SEC_VISUALS,
	SEC_NAMES,
	SEC_CONTROLS,
	SEC_SOUND,
	SEC_LOG,
	SEC_OTHER,
	SECTIONS
};
static const char *const sec_name[SECTIONS] = { "Display",  "Visuals", "Names",
						"Controls", "Sound",   "Log",
						"Other" };
static const u8 sec_display[] = { CFG_FAR,	CFG_CHAR_FAR, CFG_CHARS_FIRST,
				  CFG_LOD,	CFG_FPS,      CFG_CHARS,
				  CFG_MAP_CLOSE };
static const u8 sec_visuals[] = { CFG_CHAR_SHADE, CFG_SHADOWS,
				  CFG_GLOWS, CFG_AREA_SHADE };
static const u8 sec_names[] = { CFG_NAME_SIZE,
				CFG_NAMES + NAMES_PLAYERS,
				CFG_NAMES + NAMES_PARTY,
				CFG_NAMES + NAMES_NPCS,
				CFG_NAMES + NAMES_MONSTERS,
				CFG_NAMES + NAMES_OURS };
static const u8 sec_controls[] = { CFG_SWAP_LR,  CFG_INVERT_X,
				   CFG_INVERT_Y, CFG_ZOOM,
				   CFG_BATTLE_CAM, CFG_KEYBOARD };
static const u8 sec_sound[] = { CFG_MUSIC, CFG_EFFECTS };
static const u8 sec_other[] = { CFG_NPC_TEXT, CFG_PLAYER_TEXT, CFG_AFTER_LOGOUT,
				CFG_WAY, CFG_TEST };
static const struct {
	const u8 *rows;
	int n;
} g_sec[SECTIONS] = {
	[SEC_DISPLAY] = { sec_display, ARRAY_SIZE(sec_display) },
	[SEC_VISUALS] = { sec_visuals, ARRAY_SIZE(sec_visuals) },
	[SEC_NAMES] = { sec_names, ARRAY_SIZE(sec_names) },
	[SEC_CONTROLS] = { sec_controls, ARRAY_SIZE(sec_controls) },
	[SEC_SOUND] = { sec_sound, ARRAY_SIZE(sec_sound) },
	/* the style, each channel, the debug log */
	[SEC_LOG] = { NULL, LOG_CHANNELS + 2 },
	[SEC_OTHER] = { sec_other, ARRAY_SIZE(sec_other) },
};
static int g_cfg_section = -1; /* the section open, -1 for the list */

static int cfg_rows(void)
{
	return g_cfg_section < 0 ? SECTIONS : g_sec[g_cfg_section].n;
}

/* the open section's row at, as a CFG_ row */
static int cfg_at(int at)
{
	if (g_cfg_section != SEC_LOG)
		return g_sec[g_cfg_section].rows[at];
	return !at		  ? CFG_LOG_STYLE :
	       at <= LOG_CHANNELS ? CFG_LOG + at - 1 :
				    CFG_DEBUG;
}
/*
 * the most frames a second: 30 keeps the console cooler and steady, as
 * most zones' frames take longer than 60's allow; 60 no cap
 */
static int g_fps = 30;
/* Config opened by its tab: B shuts it, as the tab is not the Main Menu */
static int g_config_tab;
static const float g_far_steps[] = { 60, 120, 180, 240, 320, 400 };
static const float g_lod_steps[] = { 16, 32, 64, 128, 256 };
static const float g_char_far_steps[] = { 30, 50, 80, 120 };
/* seconds before the top screen's text moves on by itself, 0 never */
static const int g_text_steps[] = { 0, 2, 3, 5, 8, 12 };
static int g_npc_text_s, g_player_text_s;
/* a logout, or START offline, goes back to the sign-in menu: 0 quits */
static int g_logout_title;

static int step_of(const float *steps, int n, float v)
{
	int best = 0;

	for (int i = 1; i < n; ++i)
		if (fabsf(steps[i] - v) < fabsf(steps[best] - v))
			best = i;
	return best;
}

static void config_apply(void)
{
	audio_volume(g_music_level / 10.0f, g_effect_level / 10.0f);
	C3D_FrameRate((float)g_fps);
}

/*
 * a tab slot's Chat tab, which no Main Menu button opens: a number of
 * its own past the buttons'. Configs before TAB_VERSION 2 saved it as
 * 18, the count of buttons then; 18 is Widescan's now.
 */
#define SLOT_CHAT 64
#define OLD_SLOT_CHAT 18
#define TAB_VERSION 2

static void config_save(void)
{
	FILE *f = fopen(CONFIG_FILE, "w");

	if (!f)
		return;
	fprintf(f,
		"far=%d\nlod=%d\nmusic=%d\neffects=%d\ncharacters=%d\n"
		"map_close=%d\nkeyboard=%d\nbattle_camera=%d\nlog_compact=%d\n",
		(int)g_far, (int)g_lod, g_music_level, g_effect_level,
		g_chars_on, g_gmap_close, g_kb_full, g_battle_cam,
		g_log_compact);
	if (g_time_speed > 1)
		fprintf(f, "time_speed=%d\n", g_time_speed);
	fprintf(f, "char_far=%d\nchars_first=%d\n", (int)g_char_far,
		g_chars_first);
	fprintf(f, "fps=%d\ncrossbar=%d\nunity_chat=%d\n", g_fps, g_xb_shown,
		g_unity_chat);
	fprintf(f, "swap_shoulders=%d\ninvert_x=%d\ninvert_y=%d\n", g_swap_lr,
		g_invert_x, g_invert_y);
	fprintf(f, "camera_zoom=%d\nlens=%d\n", g_zoom_lens, (int)g_lens);
	g_lens_saved = g_lens;
	fprintf(f, "name_size=%d\nchar_shading=%d\nshadows=%d\n", g_name_size,
		g_char_shade, g_shadows);
	fprintf(f, "lamp_glows=%d\narea_shading=%d\n", g_lamp_glows,
		g_area_shade);
	fprintf(f, "npc_text=%d\nplayer_text=%d\nlogout_title=%d\n",
		g_npc_text_s, g_player_text_s, g_logout_title);
	for (int k = 0; k < NAME_GROUPS; ++k)
		fprintf(f, "names_%s=%d\n", name_key[k], g_name_show[k]);
	logchan_save(f);
	fprintf(f, "tab_version=%d\n", TAB_VERSION);
	tabslots_save(f);
	way_save(f);
	fclose(f);
}

/* the nearest of g_text_steps */
static int text_step(int v)
{
	int best = 0;

	for (int i = 1; i < (int)ARRAY_SIZE(g_text_steps); ++i)
		if (abs(g_text_steps[i] - v) < abs(g_text_steps[best] - v))
			best = i;
	return g_text_steps[best];
}

static void config_load(void)
{
	static const int slots[TAB_SLOTS] = { -1, CMD_MAP, SLOT_CHAT,
					      CMD_EMOTES, CMD_CONFIG };
	FILE *f = fopen(CONFIG_FILE, "r");
	char line[64];
	int version = 1;

	tabslots_defaults(slots);
	if (f) {
		while (fgets(line, sizeof(line), f)) {
			char *eq = strchr(line, '=');
			int v;

			if (!eq)
				continue;
			*eq = 0;
			v = atoi(eq + 1);
			if (!strcmp(line, "tab_version"))
				version = v;
			if (version < TAB_VERSION && v == OLD_SLOT_CHAT &&
			    !strncmp(line, "tab_slot", 8))
				v = SLOT_CHAT;
			if (logchan_load(line, v) || tabslots_load(line, v) ||
			    way_load_setting(line, v))
				continue;
			if (!strcmp(line, "far") && v > 0)
				g_far = (float)v;
			else if (!strcmp(line, "time_speed") && v > 0)
				g_time_speed = v;
			else if (!strcmp(line, "fps") && (v == 30 || v == 60))
				g_fps = v;
			else if (!strcmp(line, "lod") && v > 0)
				g_lod = (float)v;
			else if (!strcmp(line, "char_far") && v > 0)
				g_char_far = (float)v;
			else if (!strcmp(line, "chars_first"))
				g_chars_first = !!v;
			else if (!strcmp(line, "char_shading"))
				g_char_shade = !!v;
			else if (!strcmp(line, "shadows") && v >= 0 &&
				 v < SHADOWS_MODES)
				g_shadows = v;
			else if (!strcmp(line, "lamp_glows"))
				g_lamp_glows = !!v;
			else if (!strcmp(line, "area_shading"))
				g_area_shade = !!v;
			else if (!strcmp(line, "music"))
				g_music_level = v < 0 ? 0 : v > 10 ? 10 : v;
			else if (!strcmp(line, "effects"))
				g_effect_level = v < 0 ? 0 : v > 10 ? 10 : v;
			else if (!strcmp(line, "characters"))
				g_chars_on = !!v;
			else if (!strcmp(line, "map_close"))
				g_gmap_close = !!v;
			else if (!strcmp(line, "keyboard"))
				g_kb_full = !!v;
			else if (!strcmp(line, "camera_zoom"))
				g_zoom_lens = !!v;
			else if (!strcmp(line, "lens"))
				g_lens = g_lens_saved = fmaxf(
					LENS_WIDE, fminf(LENS_CLOSE, (float)v));
			else if (!strcmp(line, "battle_camera"))
				g_battle_cam =
					v >= BATTLE_OFF && v <= BATTLE_GAME ?
						v :
						BATTLE_BACK;
			else if (!strcmp(line, "log_compact"))
				g_log_compact = !!v;
			else if (!strcmp(line, "crossbar"))
				g_xb_shown = !!v;
			else if (!strcmp(line, "unity_chat"))
				g_unity_chat = !!v;
			else if (!strcmp(line, "swap_shoulders"))
				g_swap_lr = !!v;
			else if (!strcmp(line, "invert_x"))
				g_invert_x = !!v;
			else if (!strcmp(line, "invert_y"))
				g_invert_y = !!v;
			else if (!strcmp(line, "npc_text"))
				g_npc_text_s = text_step(v);
			else if (!strcmp(line, "player_text"))
				g_player_text_s = text_step(v);
			else if (!strcmp(line, "logout_title"))
				g_logout_title = !!v;
			else if (!strcmp(line, "name_size"))
				g_name_size = v < 0 ? 0 : v > 2 ? 2 : v;
			else if (!strncmp(line, "names_", 6))
				names_load(line + 6, v);
		}
		fclose(f);
	}
	config_apply();
}

static void text_row(int secs, struct row *r)
{
	if (secs)
		snprintf(r->right, sizeof(r->right), "< %d s >", secs);
	else
		snprintf(r->right, sizeof(r->right), "< A only >");
}

static void config_row(int k, struct row *r)
{
	static const char *const shown[] = { "Shown", "Target only", "Hidden" };
	static const char *const size[] = { "Small", "Normal", "Large" };

	if (k >= CFG_NAMES && k < CFG_NAMES_END) {
		snprintf(r->left, sizeof(r->left), "%s",
			 name_label[k - CFG_NAMES]);
		snprintf(r->right, sizeof(r->right), "< %s >",
			 shown[g_name_show[k - CFG_NAMES]]);
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s", cfg_label[k]);
	if (k >= CFG_LOG && k < CFG_DEBUG) {
		snprintf(r->left, sizeof(r->left), "Main log: %s",
			 logchan_name(k - CFG_LOG));
		snprintf(r->right, sizeof(r->right), "%s",
			 logchan_shown(k - CFG_LOG) ? "Shown" : "Hidden");
		return;
	}
	switch (k) {
	case CFG_FAR:
		snprintf(r->right, sizeof(r->right), "< %d >", (int)g_far);
		break;
	case CFG_CHAR_FAR:
		snprintf(r->right, sizeof(r->right), "< %d >", (int)g_char_far);
		break;
	case CFG_CHARS_FIRST:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_chars_first ? "On" : "Off");
		break;
	case CFG_CHAR_SHADE:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_char_shade ? "On" : "Off");
		break;
	case CFG_SHADOWS:
		snprintf(r->right, sizeof(r->right), "< %s >",
			 shadow_name[g_shadows]);
		break;
	case CFG_GLOWS:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_lamp_glows ? "On" : "Off");
		break;
	case CFG_AREA_SHADE:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_area_shade ? "On" : "Off");
		break;
	case CFG_LOD:
		snprintf(r->right, sizeof(r->right), "< %d >", (int)g_lod);
		break;
	case CFG_MUSIC:
		snprintf(r->right, sizeof(r->right), "< %d >", g_music_level);
		break;
	case CFG_EFFECTS:
		snprintf(r->right, sizeof(r->right), "< %d >", g_effect_level);
		break;
	case CFG_CHARS:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_chars_on ? "Shown" : "Hidden");
		break;
	case CFG_MAP_CLOSE:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_gmap_close ? "Close" : "Whole");
		break;
	case CFG_ZOOM:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_zoom_lens ? "Lens" : "Distance");
		break;
	case CFG_BATTLE_CAM:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_battle_cam == BATTLE_GAME ? "Game" :
			 g_battle_cam == BATTLE_BACK ? "Pulls back" :
						       "Off");
		break;
	case CFG_LOG_STYLE:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_log_compact ? "Compact" : "Game");
		break;
	case CFG_KEYBOARD:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_kb_full ? "Full width" : "Flick");
		break;
	case CFG_WAY:
		snprintf(r->right, sizeof(r->right), "< %s >",
			 way_mode_name(way_mode()));
		break;
	case CFG_FPS:
		snprintf(r->right, sizeof(r->right), "< %s >",
			 g_fps == 30 ? "30 a second" : "No cap");
		break;
	case CFG_TEST:
		snprintf(r->right, sizeof(r->right), "< %s >", perf_name());
		break;
	case CFG_SWAP_LR:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_swap_lr ? "Swapped" : "Off");
		break;
	case CFG_INVERT_X:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_invert_x ? "On" : "Off");
		break;
	case CFG_INVERT_Y:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_invert_y ? "On" : "Off");
		break;
	case CFG_NAME_SIZE:
		snprintf(r->right, sizeof(r->right), "< %s >",
			 size[g_name_size]);
		break;
	case CFG_NPC_TEXT:
		text_row(g_npc_text_s, r);
		break;
	case CFG_PLAYER_TEXT:
		text_row(g_player_text_s, r);
		break;
	case CFG_AFTER_LOGOUT:
		snprintf(r->right, sizeof(r->right), "< %s >",
			 g_logout_title ? "Sign-in menu" : "Quit");
		break;
	default:
		snprintf(r->right, sizeof(r->right), "A: open");
		break;
	}
}

static void draw_tab_row(void);

static void config_row_at(int at, struct row *r)
{
	if (g_cfg_section >= 0) {
		config_row(cfg_at(at), r);
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s", sec_name[at]);
	snprintf(r->right, sizeof(r->right), "A: open");
}

/* opened by its tab, the tabs stay under it, to leave it by */
static void page_config(void)
{
	char title[32];

	snprintf(title, sizeof(title), "Config%s%s",
		 g_cfg_section < 0 ? "" : ": ",
		 g_cfg_section < 0 ? "" : sec_name[g_cfg_section]);
	page_list(title, "", cfg_rows(), g_main_at, g_main_top, config_row_at,
		  "",
		  g_cfg_section < 0 ? (g_config_tab ? "" : "A: open  B: back") :
				      "Left, right or A: change  B: back");
	if (g_config_tab)
		draw_tab_row();
}

static void shut_main(void);

static int step(int at, int n, int dir)
{
	at += dir;
	return at < 0 ? 0 : at >= n ? n - 1 : at;
}

static int text_change(int secs, int dir)
{
	int n = (int)ARRAY_SIZE(g_text_steps), at = 0;

	while (at < n && g_text_steps[at] != secs)
		++at;
	return g_text_steps[step(at < n ? at : 0, n, dir)];
}

static void config_pad(u32 down)
{
	int dir = down & KEY_DLEFT ? -1 : down & (KEY_DRIGHT | KEY_A) ? 1 : 0;
	int n, k;

	if (down & KEY_B && g_cfg_section >= 0) {
		g_main_at = g_cfg_section;
		g_main_top = 0;
		g_cfg_section = -1;
		return;
	}
	if (g_cfg_section < 0) {
		if (down & KEY_A) {
			g_cfg_section = g_main_at;
			g_main_at = 0;
			g_main_top = 0;
			return;
		}
		if (!(down & KEY_B))
			return;
	}
	if (down & KEY_B && g_config_tab) {
		g_config_tab = 0;
		shut_main();
		return;
	}
	if (down & KEY_B) {
		page_leave();
		page_enter(MAIN_TOP);
		return;
	}
	k = cfg_at(g_main_at);
	/* the debug log: the old Debug tab's text */
	if (down & KEY_A && k == CFG_DEBUG) {
		g_config_tab = 0;
		page_leave();
		g_main = MAIN_SHUT;
		set_tab(TAB_DEBUG);
		return;
	}
	if (!dir || k == CFG_DEBUG)
		return;
	if (k >= CFG_NAMES && k < CFG_NAMES_END) {
		g_name_show[k - CFG_NAMES] =
			(g_name_show[k - CFG_NAMES] + 3 + dir) % 3;
		config_save();
		return;
	}
	switch (k) {
	case CFG_FAR:
		n = (int)ARRAY_SIZE(g_far_steps);
		g_far = g_far_steps[step(step_of(g_far_steps, n, g_far), n,
					 dir)];
		break;
	case CFG_CHARS_FIRST:
		g_chars_first = !g_chars_first;
		g_cell_cap = NO_CAP;
		break;
	case CFG_CHAR_SHADE:
		g_char_shade = !g_char_shade;
		break;
	case CFG_SHADOWS:
		g_shadows = step(g_shadows, SHADOWS_MODES, dir);
		break;
	case CFG_GLOWS:
		g_lamp_glows = !g_lamp_glows;
		break;
	case CFG_AREA_SHADE:
		g_area_shade = !g_area_shade;
		break;
	case CFG_CHAR_FAR:
		n = (int)ARRAY_SIZE(g_char_far_steps);
		g_char_far = g_char_far_steps[step(
			step_of(g_char_far_steps, n, g_char_far), n, dir)];
		break;
	case CFG_LOD:
		n = (int)ARRAY_SIZE(g_lod_steps);
		g_lod = g_lod_steps[step(step_of(g_lod_steps, n, g_lod), n,
					 dir)];
		break;
	case CFG_MUSIC:
		g_music_level = step(g_music_level, 11, dir);
		break;
	case CFG_EFFECTS:
		g_effect_level = step(g_effect_level, 11, dir);
		break;
	case CFG_CHARS:
		g_chars_on = !g_chars_on;
		break;
	case CFG_MAP_CLOSE:
		g_gmap_close = !g_gmap_close;
		g_gmap_zoom = -1;
		break;
	case CFG_ZOOM:
		g_zoom_lens = !g_zoom_lens;
		break;
	case CFG_BATTLE_CAM:
		g_battle_cam = (g_battle_cam + 1) % (BATTLE_GAME + 1);
		break;
	case CFG_LOG_STYLE:
		g_log_compact = !g_log_compact;
		break;
	case CFG_FPS:
		g_fps = g_fps == 30 ? 60 : 30;
		log_line("frame rate: %d\n", g_fps);
		break;
	case CFG_TEST: {
		/* no characters while that test runs */
		int was = perf_test() == PERF_NO_CHARS;
		int now = perf_step(dir) == PERF_NO_CHARS;

		if (was != now)
			g_chars_on = !now;
		break;
	}
	case CFG_KEYBOARD:
		g_kb_full = !g_kb_full;
		break;
	case CFG_WAY:
		way_set_mode(way_mode() + dir);
		break;
	case CFG_SWAP_LR:
		g_swap_lr = !g_swap_lr;
		break;
	case CFG_INVERT_X:
		g_invert_x = !g_invert_x;
		break;
	case CFG_INVERT_Y:
		g_invert_y = !g_invert_y;
		break;
	case CFG_NAME_SIZE:
		g_name_size = step(g_name_size, 3, dir);
		break;
	case CFG_NPC_TEXT:
		g_npc_text_s = text_change(g_npc_text_s, dir);
		break;
	case CFG_PLAYER_TEXT:
		g_player_text_s = text_change(g_player_text_s, dir);
		break;
	case CFG_AFTER_LOGOUT:
		g_logout_title = !g_logout_title;
		break;
	default:
		logchan_toggle(k - CFG_LOG);
		break;
	}
	config_apply();
	config_save();
}

/*
 * Synthesis (the game's Crystal Synthesis): a crystal and up to 8
 * ingredients from the inventory, sent as the game sends them (0x096).
 * When our animation (0x030) has played the synthesis is ended (0x059)
 * and the result (0x06F) goes to the chat.
 */
#define SYNTH_MOST 8
#define SYNTH_HEAD 2 /* rows before the items: Synthesize, the crystal */
#define SYNTH_END_MS 4000 /* the animation's length, about */
static int g_synth_crystal = -1; /* its inventory slot */
static u8 g_synth_slot[SYNTH_MOST];
static int g_synth_n;
static u64 g_synth_end; /* when to end ours, 0 for none */
static u32 g_synth_starts, g_synths;

static int is_crystal(u16 id)
{
	return (id >= 4096 && id <= 4103) || (id >= 4238 && id <= 4245);
}

/* the inventory's slots that are not crystals */
static int synth_items(u8 *out)
{
	u8 slots[XI_BAG_SLOTS];
	int n = inventory(slots), k = 0;

	for (int i = 0; i < n; ++i)
		if (!is_crystal(g_zone.bag[0][slots[i]].id))
			out[k++] = slots[i];
	return k;
}

static int synth_used(u8 slot)
{
	int n = 0;

	for (int i = 0; i < g_synth_n; ++i)
		n += g_synth_slot[i] == slot;
	return n;
}

static void synth_row(int k, struct row *r)
{
	u8 slots[XI_BAG_SLOTS];
	const struct xi_item *it;

	if (k == 0) {
		snprintf(r->left, sizeof(r->left), "Synthesize");
		snprintf(r->right, sizeof(r->right), "%d of %d", g_synth_n,
			 SYNTH_MOST);
		r->colour = g_synth_crystal >= 0 && g_synth_n ? UI_WHITE :
								UI_GREY;
		return;
	}
	if (k == 1) {
		it = g_synth_crystal >= 0 ? &g_zone.bag[0][g_synth_crystal] :
					    NULL;
		snprintf(r->left, sizeof(r->left), "%s",
			 it && it->id ? item_name(it->id) : "Choose a crystal");
		snprintf(r->right, sizeof(r->right), "crystal");
		return;
	}
	if (k - SYNTH_HEAD >= synth_items(slots))
		return;
	it = &g_zone.bag[0][slots[k - SYNTH_HEAD]];
	snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
	if (synth_used(slots[k - SYNTH_HEAD]))
		snprintf(r->right, sizeof(r->right), "%d of %lu",
			 synth_used(slots[k - SYNTH_HEAD]),
			 (unsigned long)it->count);
	else
		snprintf(r->right, sizeof(r->right), "x%lu",
			 (unsigned long)it->count);
}

static int synth_rows(void)
{
	u8 slots[XI_BAG_SLOTS];

	return SYNTH_HEAD + synth_items(slots);
}

static void page_synth(void)
{
	page_list("Synthesis", "", synth_rows(), g_main_at, g_main_top,
		  synth_row, "", "A: add or choose  Y: take out  B: back");
}

/* the next crystal in the inventory after the one chosen */
static void synth_next_crystal(void)
{
	u8 slots[XI_BAG_SLOTS];
	int n = inventory(slots), first = -1, pick = -1;

	for (int i = 0; i < n; ++i) {
		if (!is_crystal(g_zone.bag[0][slots[i]].id))
			continue;
		if (first < 0)
			first = slots[i];
		if (pick < 0 && slots[i] > g_synth_crystal)
			pick = slots[i];
	}
	g_synth_crystal = pick >= 0 ? pick : first;
}

static void emote_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "/%s", emote_command(k));
}

/* 1 while the Emotes page shows as opened by its tab, as Config's */
static int g_emote_tab;

static void page_emote(void)
{
	page_list("Emotes", "", emote_count(), g_main_at, g_main_top, emote_row,
		  "",
		  g_emote_tab ? "A: at the target  B: close" :
				"A: at the target  B: back  X: close");
	if (g_emote_tab)
		draw_tab_row();
}

/* A sends the emote at the target, or at ourselves for none */
static void emote_pad(u32 down)
{
	int t = g_target >= 0 ? g_target : g_zone.self_index;
	u32 id = g_target >= 0 ? g_zone.entity[t].id : g_login.character;

	if (down & KEY_B && g_emote_tab) {
		g_emote_tab = 0;
		shut_main();
		return;
	}
	if (down & KEY_B) {
		page_leave();
		page_enter(MAIN_TOP);
		return;
	}
	if (!(down & KEY_A))
		return;
	emote_send(&g_zone, g_main_at, id, (u16)t, g_zone.stats.job);
	log_line("emote /%s sent at %08lx\n", emote_command(g_main_at), id);
}

static void synth_pad(u32 down)
{
	u8 slots[XI_BAG_SLOTS];
	int n = synth_items(slots), k = g_main_at - SYNTH_HEAD;

	if (down & KEY_A && g_main_at == 0 && g_synth_crystal >= 0 &&
	    g_synth_n) {
		u16 ids[SYNTH_MOST];

		for (int i = 0; i < g_synth_n; ++i)
			ids[i] = g_zone.bag[0][g_synth_slot[i]].id;
		xi_zone_synth(&g_zone, g_zone.bag[0][g_synth_crystal].id,
			      g_synth_crystal, g_synth_n, ids, g_synth_slot);
		chat_line(0, "Synthesizing...");
		log_line("synth: crystal %d, %d items\n", g_synth_crystal,
			 g_synth_n);
	} else if (down & KEY_A && g_main_at == 1) {
		synth_next_crystal();
	} else if (down & KEY_A && k >= 0 && k < n && g_synth_n < SYNTH_MOST &&
		   (u32)synth_used(slots[k]) < g_zone.bag[0][slots[k]].count) {
		g_synth_slot[g_synth_n++] = slots[k];
	} else if (down & KEY_Y && k >= 0 && k < n) {
		for (int i = g_synth_n - 1; i >= 0; --i)
			if (g_synth_slot[i] == slots[k]) {
				memmove(g_synth_slot + i, g_synth_slot + i + 1,
					(size_t)(g_synth_n - i - 1));
				--g_synth_n;
				break;
			}
	} else if (down & KEY_B) {
		page_leave();
		page_enter(MAIN_TOP);
	}
}

/* each frame: our animation ended, and the result told */
static void synth_tick(void)
{
	static const char *const why[] = {
		"",
		"The synthesis failed.",
		"The synthesis was interrupted.",
		"There is no such recipe.",
		"The synthesis was cancelled.",
		"The synthesis failed, and the crystal was lost.",
		"Your skill is too low for this synthesis.",
		"You cannot hold another of that rare item.",
	};
	char line[96];

	if (g_zone.synth_starts != g_synth_starts) {
		g_synth_starts = g_zone.synth_starts;
		if (g_zone.synth_actor == g_login.character)
			g_synth_end = osGetTime() + SYNTH_END_MS;
	}
	if (g_synth_end && osGetTime() >= g_synth_end) {
		g_synth_end = 0;
		xi_zone_ask(&g_zone, 0x059);
	}
	if (g_zone.synths == g_synths)
		return;
	g_synths = g_zone.synths;
	if (!g_zone.synth_result && g_zone.synth_item)
		snprintf(line, sizeof(line), "You synthesized %s x%u.",
			 item_name(g_zone.synth_item), g_zone.synth_count);
	else
		snprintf(line, sizeof(line), "%s",
			 g_zone.synth_result < 8 ? why[g_zone.synth_result] :
						   "The synthesis failed.");
	chat_line(0, line);
	g_synth_n = 0;
	g_synth_crystal = -1;
}

/*
 * Status's pages past our profile: our jobs' levels (0x01B), skills
 * (0x062), merits and job points (0x063) and currencies (0x113, 0x118),
 * as struct xi_zone keeps them. The skills are numbered as the game
 * numbers them: combat 1 to 31, magic 32 to 45, crafts 48 to 57.
 */
enum {
	STAT_PROFILE,
	STAT_DETAILS,
	STAT_JOBS,
	STAT_COMBAT,
	STAT_MAGIC,
	STAT_CRAFTS,
	STAT_MERITS,
	STAT_JOB_POINTS,
	STAT_CURRENCIES,
	STAT_UNITY,
	STAT_EFFECTS,
	STAT_COPY,
	STAT_PAGES
};
static const char *const stat_page[STAT_PAGES] = {
	"Profile",	"Details",	"Job Levels", "Combat Skills",
	"Magic Skills", "Craft Skills", "Merits",     "Job Points",
	"Currencies",	"Unity",	"Effects",    "Copy for offline",
};
#define DETAILS 13
static const struct {
	u8 id;
	const char *name;
} g_skill[] = {
	{ 1, "Hand-to-Hand" },
	{ 2, "Dagger" },
	{ 3, "Sword" },
	{ 4, "Great Sword" },
	{ 5, "Axe" },
	{ 6, "Great Axe" },
	{ 7, "Scythe" },
	{ 8, "Polearm" },
	{ 9, "Katana" },
	{ 10, "Great Katana" },
	{ 11, "Club" },
	{ 12, "Staff" },
	{ 22, "Automaton Melee" },
	{ 23, "Automaton Archery" },
	{ 24, "Automaton Magic" },
	{ 25, "Archery" },
	{ 26, "Marksmanship" },
	{ 27, "Throwing" },
	{ 28, "Guard" },
	{ 29, "Evasion" },
	{ 30, "Shield" },
	{ 31, "Parrying" },
	{ 32, "Divine Magic" },
	{ 33, "Healing Magic" },
	{ 34, "Enhancing Magic" },
	{ 35, "Enfeebling Magic" },
	{ 36, "Elemental Magic" },
	{ 37, "Dark Magic" },
	{ 38, "Summoning Magic" },
	{ 39, "Ninjutsu" },
	{ 40, "Singing" },
	{ 41, "String Instrument" },
	{ 42, "Wind Instrument" },
	{ 43, "Blue Magic" },
	{ 44, "Geomancy" },
	{ 45, "Handbell" },
	{ 48, "Fishing" },
	{ 49, "Woodworking" },
	{ 50, "Smithing" },
	{ 51, "Goldsmithing" },
	{ 52, "Clothcraft" },
	{ 53, "Leathercraft" },
	{ 54, "Bonecraft" },
	{ 55, "Alchemy" },
	{ 56, "Cooking" },
	{ 57, "Synergy" },
};
#define SKILLS ((int)ARRAY_SIZE(g_skill))
#define FIRST_MAGIC 32
#define FIRST_CRAFT 48
#define JOBS 22
static const char *const craft_rank[] = {
	"Amateur",    "Recruit",   "Initiate", "Novice", "Apprentice",
	"Journeyman", "Craftsman", "Artisan",  "Adept",	 "Veteran",
	"Expert",     "Authority", "Luminary", "Master",
};
/* the currencies shown: which message (1 0x113, 2 0x118), where, bytes */
static const struct {
	const char *name;
	u8 which, at, size;
} g_currency[] = {
	{ "Conquest Points (S)", 1, 0x04, 4 },
	{ "Conquest Points (B)", 1, 0x08, 4 },
	{ "Conquest Points (W)", 1, 0x0C, 4 },
	{ "Beastman Seals", 1, 0x10, 2 },
	{ "Kindred Seals", 1, 0x12, 2 },
	{ "Kindred Crests", 1, 0x14, 2 },
	{ "High Kindred Crests", 1, 0x16, 2 },
	{ "Sacred Kindred Crests", 1, 0x18, 2 },
	{ "Ancient Beastcoins", 1, 0x1A, 2 },
	{ "Valor Points", 1, 0x1C, 2 },
	{ "Cinders", 1, 0x44, 4 },
	{ "Fellow Points", 1, 0x54, 4 },
	{ "Moblin Marbles", 1, 0x68, 4 },
	{ "Sparks of Eminence", 1, 0x74, 4 },
	{ "Imperial Standing", 1, 0x7C, 4 },
	{ "Nyzul Tokens", 1, 0x94, 4 },
	{ "Zeni", 1, 0x98, 4 },
	{ "Jettons", 1, 0x9C, 4 },
	{ "Therion Ichor", 1, 0xA0, 4 },
	{ "Allied Notes", 1, 0xA4, 4 },
	{ "Login Points", 1, 0xAA, 2 },
	{ "Cruor", 1, 0xAC, 4 },
	{ "Resistance Credits", 1, 0xB0, 4 },
	{ "Dominion Notes", 1, 0xB4, 4 },
	{ "Traverser Stones", 1, 0xC0, 4 },
	{ "Voidstones", 1, 0xC4, 4 },
	{ "Reclamation Marks", 1, 0xE0, 4 },
	{ "Unity Accolades", 1, 0xE4, 4 },
	{ "Deeds", 1, 0xF8, 4 },
	{ "Bayld", 2, 0x04, 4 },
	{ "Kinetic Units", 2, 0x08, 2 },
	{ "Obsidian Fragments", 2, 0x0C, 4 },
	{ "Escha Beads", 2, 0x4A, 2 },
	{ "Escha Silt", 2, 0x4C, 4 },
	{ "Potpourri", 2, 0x50, 4 },
	{ "Hallmarks", 2, 0x54, 4 },
	{ "Badges of Gallantry", 2, 0x5C, 4 },
	{ "Crafter Points", 2, 0x60, 4 },
	{ "Domain Points", 2, 0x84, 4 },
	{ "Mog Segments", 2, 0x8C, 4 },
	{ "Gallimaufry", 2, 0x90, 4 },
};
#define CURRENCIES ((int)ARRAY_SIZE(g_currency))
static int g_stat_page;
static u32 g_status_shown;
/* the merit category open on the Merits page, or 0 for its top */
static int g_merit_cat;
/* the job open on the Job Points page, or 0 for its top */
static int g_jp_job;
#define MERIT_HEAD 3 /* the Merits page's rows before its categories */

/* the skills of a page: their places in g_skill, how many */
static int skills_of(int page, int *out)
{
	int n = 0;

	for (int i = 0; i < SKILLS; ++i) {
		int id = g_skill[i].id;

		if ((page == STAT_COMBAT && id < FIRST_MAGIC) ||
		    (page == STAT_MAGIC && id >= FIRST_MAGIC &&
		     id < FIRST_CRAFT) ||
		    (page == STAT_CRAFTS && id >= FIRST_CRAFT))
			out[n++] = i;
	}
	return n;
}

static u16 status_word(const u8 *m, int at)
{
	return (u16)(m[at] | m[at + 1] << 8);
}

/*
 * A merit's category: its number's 0x40 step. A job's second group is
 * numbered 0x680 past its first, and shows under the same job.
 */
static int merit_cat(u16 id)
{
	return (id >= 0x800 ? id - 0x680 : id) >> 6;
}

/* the categories we have merits in, in order, and how many */
static int merit_cats(int *out)
{
	u64 seen = 0;
	int n = 0;

	for (int i = 0; i < g_zone.merit_count; ++i)
		seen |= 1ull << (merit_cat(g_zone.merit[i].id) & 63);
	for (int c = 1; c < 64; ++c)
		if (seen >> c & 1)
			out[n++] = c;
	return n;
}

/* a category's merits, as places in g_zone.merit, in order of number */
static int merits_of(int cat, int *out)
{
	int n = 0;

	for (int i = 0; i < g_zone.merit_count; ++i) {
		int at = n;

		if (merit_cat(g_zone.merit[i].id) != cat)
			continue;
		while (at > 0 &&
		       g_zone.merit[out[at - 1]].id > g_zone.merit[i].id) {
			out[at] = out[at - 1];
			--at;
		}
		out[at] = i;
		++n;
	}
	return n;
}

/* a job's job points, as places in g_zone.job_point, in order */
static int job_points_of(int job, int *out)
{
	int n = 0;

	for (int i = 0; i < g_zone.njob_points; ++i) {
		int at = n;

		if (g_zone.job_point[i].id >> 5 != job)
			continue;
		while (at > 0 && g_zone.job_point[out[at - 1]].id >
					 g_zone.job_point[i].id) {
			out[at] = out[at - 1];
			--at;
		}
		out[at] = i;
		++n;
	}
	return n;
}

/* the job point under the Job Points page's cursor, or NULL */
static const struct xi_job_point *jp_at(void)
{
	int k[XI_JOB_POINTS];

	if (g_main != MAIN_STAT_ROWS || g_stat_page != STAT_JOB_POINTS ||
	    !g_jp_job || g_main_at >= job_points_of(g_jp_job, k))
		return NULL;
	return &g_zone.job_point[k[g_main_at]];
}

/* the merit under the Merits page's cursor, or NULL */
static const struct xi_merit *merit_at(void)
{
	int k[XI_MERITS];

	if (g_main != MAIN_STAT_ROWS || g_stat_page != STAT_MERITS ||
	    !g_merit_cat || g_main_at >= merits_of(g_merit_cat, k))
		return NULL;
	return &g_zone.merit[k[g_main_at]];
}

/*
 * Status's Unity page, as the PC client's: its menu (UNITY_MENU), Unity
 * Info, Ranking Info and a week's ranking. The words are the client's
 * (string table 0xC, file 55653: 0x18B on, the leaders from 0x193).
 */
enum {
	UNITY_MENU,
	UNITY_INFO,
	UNITY_RANKINGS,
	UNITY_LAST_WEEK,
	UNITY_THIS_WEEK
};
enum { UNITY_ROW_INFO, UNITY_ROW_RANKINGS, UNITY_ROW_LISTS, UNITY_ROWS };
#define UNITY_INFO_ROWS 7
#define UNITY_CHAT_ROW 5
#define UNITY_LEADERS 11
#define UNITY_MOST_POINTS 999999
#define UNITY_MOST_ACCOLADES 99999
static int g_unity_view;
static const char *const g_unity_leader[UNITY_LEADERS + 1] = {
	"None",		 "Pieuje",   "Ayame",	   "Invincible Shield",
	"Apururu",	 "Maat",     "Aldo",	   "Jakoh Wahcondalo",
	"Naja Salaheem", "Flaviria", "Yoran-Oran", "Sylvie",
};

/*
 * A week's ranking as the client works it out (FFXiMain 0x100fda80): a
 * Unity's points are its points over its members (0 with none), the
 * Unities sorted most first, ties by number; a rank is shared by equal
 * points and the next skips past them (1, 2, 2, 4). With all at 0 none
 * has a rank (0, shown "--").
 */
static void unity_ranking(int week, u32 points[XI_UNITIES],
			  u8 order[XI_UNITIES], u8 rank[XI_UNITIES])
{
	const struct xi_zone *z = &g_zone;
	int any = 0;

	for (int k = 0; k < XI_UNITIES; ++k) {
		u32 members = z->unity_members[week][k];

		points[k] = members ? z->unity_points[week][k] / members : 0;
		order[k] = (u8)k;
		rank[k] = 0;
		any |= points[k] != 0;
	}
	if (!any)
		return;
	for (int i = 1; i < XI_UNITIES; ++i)
		for (int j = i;
		     j > 0 && points[order[j]] > points[order[j - 1]]; --j) {
			u8 t = order[j];

			order[j] = order[j - 1];
			order[j - 1] = t;
		}
	rank[order[0]] = 1;
	for (int i = 1; i < XI_UNITIES; ++i)
		rank[order[i]] = points[order[i]] == points[order[i - 1]] ?
					 rank[order[i - 1]] :
					 (u8)(i + 1);
}

static void unity_result(int week, struct row *r)
{
	u32 points[XI_UNITIES];
	u8 order[XI_UNITIES], rank[XI_UNITIES];
	int k = g_zone.unity < XI_UNITIES ? g_zone.unity : 0;

	unity_ranking(week, points, order, rank);
	if (!rank[k] || !k) {
		snprintf(r->right, sizeof(r->right), "--");
		return;
	}
	snprintf(r->right, sizeof(r->right), "%u  %lupt", rank[k],
		 (unsigned long)(points[k] < UNITY_MOST_POINTS ?
					 points[k] :
					 UNITY_MOST_POINTS));
}

static int unity_rows(void)
{
	switch (g_unity_view) {
	case UNITY_INFO:
		return UNITY_INFO_ROWS;
	case UNITY_RANKINGS:
		return 2;
	case UNITY_LAST_WEEK:
	case UNITY_THIS_WEEK:
		return UNITY_LEADERS;
	}
	return UNITY_ROWS;
}

static void unity_row(int k, struct row *r)
{
	static const char *const menu[UNITY_ROWS] = { "Unity Info",
						      "Ranking Info",
						      "Unity Lists" };
	static const char *const info[UNITY_INFO_ROWS] = {
		"Current Unity:",
		"Ranking Results:",
		"Partial Ranking Results:",
		"Personal Evaluation:",
		"Partial Personal Evaluation",
		"Unity chat settings:",
		"Unity Accolades",
	};
	const struct xi_zone *z = &g_zone;

	switch (g_unity_view) {
	case UNITY_MENU:
		snprintf(r->left, sizeof(r->left), "%s", menu[k]);
		if (k == UNITY_ROW_LISTS && !z->unity)
			r->colour = UI_GREY;
		break;
	case UNITY_INFO:
		snprintf(r->left, sizeof(r->left), "%s", info[k]);
		if (k == 0)
			snprintf(r->right, sizeof(r->right), "%s",
				 g_unity_leader[z->unity <= UNITY_LEADERS ?
							z->unity :
							0]);
		else if (k == 1 || k == 2)
			unity_result(k == 2, r);
		else if (k == 3 || k == 4)
			snprintf(r->right, sizeof(r->right), "%upt",
				 z->unity_personal[k == 4]);
		else if (k == UNITY_CHAT_ROW)
			snprintf(r->right, sizeof(r->right), "%s",
				 z->unity_chat ? "Active" : "Inactive");
		else
			snprintf(r->right, sizeof(r->right), "%lu/%u",
				 (unsigned long)z->unity_accolades,
				 UNITY_MOST_ACCOLADES);
		break;
	case UNITY_RANKINGS:
		snprintf(r->left, sizeof(r->left), "%s",
			 k ? "Partial Ranking Results" : "Ranking Results");
		break;
	default: {
		u32 points[XI_UNITIES];
		u8 order[XI_UNITIES], rank[XI_UNITIES], at = 0;
		int u = 0;

		unity_ranking(g_unity_view == UNITY_THIS_WEEK, points, order,
			      rank);
		/* the leaders in their order, leader 0 left out */
		for (int i = 0, n = 0; i < XI_UNITIES; ++i)
			if (order[i] && n++ == k)
				at = order[i];
		u = at;
		if (rank[u])
			snprintf(r->left, sizeof(r->left), "%u  %s", rank[u],
				 g_unity_leader[u]);
		else
			snprintf(r->left, sizeof(r->left), "--  %s",
				 g_unity_leader[u]);
		snprintf(r->right, sizeof(r->right), "%lupt",
			 (unsigned long)(points[u] < UNITY_MOST_POINTS ?
						 points[u] :
						 UNITY_MOST_POINTS));
		if (u == z->unity)
			r->colour = UI_GOLD;
		break;
	}
	}
}

/* A or B on the Unity page; 1 when it took the press */
static int unity_pad(u32 down)
{
	if (down & KEY_B && g_unity_view != UNITY_MENU) {
		g_main_at = g_unity_view == UNITY_INFO ? UNITY_ROW_INFO :
			    g_unity_view == UNITY_RANKINGS ?
							 UNITY_ROW_RANKINGS :
			    g_unity_view == UNITY_THIS_WEEK ? 1 :
							      0;
		g_unity_view = g_unity_view >= UNITY_LAST_WEEK ?
				       UNITY_RANKINGS :
				       UNITY_MENU;
		g_main_top = 0;
		return 1;
	}
	if (!(down & KEY_A))
		return 0;
	switch (g_unity_view) {
	case UNITY_MENU:
		if (g_main_at == UNITY_ROW_LISTS) {
			if (g_zone.unity)
				search_unity("", g_zone.unity);
			else
				say_long("You are not in a Unity.");
			return 1;
		}
		g_unity_view = g_main_at == UNITY_ROW_INFO ? UNITY_INFO :
							     UNITY_RANKINGS;
		break;
	case UNITY_INFO:
		if (g_main_at == UNITY_CHAT_ROW && g_zone.unity) {
			g_unity_chat = !g_zone.unity_chat;
			g_zone.unity_chat_on = (u8)g_unity_chat;
			config_save();
			xi_zone_unity_chat(&g_zone, g_zone.unity_chat_on);
			log_line("unity chat %s\n",
				 g_zone.unity_chat ? "off" : "on");
		}
		return 1;
	case UNITY_RANKINGS:
		g_unity_view = g_main_at ? UNITY_THIS_WEEK : UNITY_LAST_WEEK;
		xi_zone_unity_ask(&g_zone, g_main_at);
		break;
	default:
		return 1;
	}
	g_main_at = g_main_top = 0;
	return 1;
}

/* our effects (0x063 kind 9's icons) into e: how many */
static int our_effects(int *e)
{
	int n = 0;

	for (int i = 0; i < XI_EFFECTS; ++i)
		if (g_zone.effects[i] && g_zone.effects[i] != 0x0FF)
			e[n++] = g_zone.effects[i];
	return n;
}

static int effect_left(u16 e, u32 *used);

/* Status → Effects: an effect of ours and how long it has left */
static void our_effect_row(int k, struct row *r)
{
	int e[XI_EFFECTS], left = -1;
	u32 used = 0;

	if (k >= our_effects(e))
		return;
	snprintf(r->left, sizeof(r->left), "%s",
		 name_in(&g_statuses, (u16)e[k]));
	for (int j = 0; j <= k; ++j)
		if (e[j] == e[k])
			left = effect_left((u16)e[k], &used);
	if (left >= 0)
		snprintf(r->right, sizeof(r->right), "%d:%02d", left / 60,
			 left % 60);
}

/*
 * A on an effect cancels it, as a right-click on its icon does on the
 * PC (0x0F1); the server says which it lets go
 */
static void cancel_effect(int k)
{
	int e[XI_EFFECTS];

	if (k >= our_effects(e))
		return;
	xi_zone_cancel_buff(&g_zone, (u16)e[k]);
	log_line("cancel effect %d\n", e[k]);
}

static int stat_rows(void)
{
	int c[64];
	int k[XI_MERITS]; /* also enough for skills_of() */

	switch (g_stat_page) {
	case STAT_JOBS:
		return JOBS;
	case STAT_JOB_POINTS:
		return g_jp_job ? job_points_of(g_jp_job, k) : JOBS;
	case STAT_MERITS:
		return g_merit_cat ? merits_of(g_merit_cat, k) :
				     MERIT_HEAD + merit_cats(c);
	case STAT_DETAILS:
		return DETAILS;
	case STAT_CURRENCIES:
		return CURRENCIES;
	case STAT_UNITY:
		return unity_rows();
	case STAT_EFFECTS:
		return our_effects(k);
	default:
		return skills_of(g_stat_page, k);
	}
}

/*
 * The Merits page: our points and what we earn, then a row a category;
 * in a category, a row a merit with its upgrades and the next's cost.
 * 0x063's word at 0xA has the merit points in its low 7 bits, bit 13
 * set when we may earn limit points and bit 15 while we do.
 */
static void merit_row(int k, struct row *r)
{
	const struct xi_zone *z = &g_zone;
	u16 w = status_word(z->merits, 0x0A);
	int c[64], m[XI_MERITS];

	if (g_merit_cat) {
		const struct xi_merit *e;

		if (k >= merits_of(g_merit_cat, m))
			return;
		e = &z->merit[m[k]];
		snprintf(r->left, sizeof(r->left), "%s",
			 name_in(&g_merit_names, e->id));
		if (e->next)
			snprintf(r->right, sizeof(r->right), "%u  next %u",
				 e->count, e->next);
		else
			snprintf(r->right, sizeof(r->right), "%u", e->count);
		r->colour = e->count ? UI_WHITE : UI_GREY;
		return;
	}
	switch (k) {
	case 0:
		snprintf(r->left, sizeof(r->left), "Merit points");
		snprintf(r->right, sizeof(r->right), "%u / %u", w & 0x7F,
			 z->merits[0x0C]);
		break;
	case 1:
		snprintf(r->left, sizeof(r->left), "Limit points");
		snprintf(r->right, sizeof(r->right), "%u",
			 status_word(z->merits, 8));
		break;
	case 2:
		snprintf(r->left, sizeof(r->left), "Earn");
		snprintf(r->right, sizeof(r->right), "%s",
			 w & 0x8000 ? "Limit points" : "Experience");
		r->colour = w & 0x2000 ? UI_WHITE : UI_GREY;
		break;
	default: {
		int n = merit_cats(c), spent = 0, cat, count;

		if (k - MERIT_HEAD >= n)
			return;
		cat = c[k - MERIT_HEAD];
		count = merits_of(cat, m);
		for (int i = 0; i < count; ++i)
			spent += z->merit[m[i]].count;
		snprintf(r->left, sizeof(r->left), "%s",
			 name_in(&g_merit_names, (u16)(2 * cat)));
		snprintf(r->right, sizeof(r->right), "%d", spent);
		break;
	}
	}
}

/* Details: experience, nation, rank, home point, title, resistances */
static void stat_detail(int k, struct row *r)
{
	static const char *const nation[] = { "San d'Oria", "Bastok",
					      "Windurst" };
	static const char *const element[] = { "Fire",	"Ice",	     "Wind",
					       "Earth", "Lightning", "Water",
					       "Light", "Dark" };
	const struct xi_stats *s = &g_zone.stats;

	switch (k) {
	case 0:
		snprintf(r->left, sizeof(r->left), "Experience");
		snprintf(r->right, sizeof(r->right), "%u/%u", s->exp,
			 s->exp_next);
		break;
	case 1:
		snprintf(r->left, sizeof(r->left), "Nation");
		snprintf(r->right, sizeof(r->right), "%s",
			 s->nation < 3 ? nation[s->nation] : "-");
		break;
	case 2:
		snprintf(r->left, sizeof(r->left), "Rank");
		snprintf(r->right, sizeof(r->right), "%u (%u%%)", s->rank,
			 s->rank_points * 100 / 0xFFF);
		break;
	case 3:
		snprintf(r->left, sizeof(r->left), "Home Point");
		snprintf(r->right, sizeof(r->right), "%s",
			 name_in(&g_zone_names, s->home));
		break;
	case 4:
		snprintf(r->left, sizeof(r->left), "Title");
		snprintf(r->right, sizeof(r->right), "%s",
			 name_in(&g_title_names, s->title));
		break;
	default:
		snprintf(r->left, sizeof(r->left), "%s resistance",
			 element[k - 5]);
		snprintf(r->right, sizeof(r->right), "%d", s->resist[k - 5]);
		break;
	}
}

static void stat_page_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s", stat_page[k]);
}

static void stat_row(int k, struct row *r)
{
	const struct xi_zone *z = &g_zone;
	int idx[SKILLS];

	switch (g_stat_page) {
	case STAT_DETAILS:
		stat_detail(k, r);
		break;
	case STAT_JOBS: {
		u8 level = z->job_info[0x49 + k];

		snprintf(r->left, sizeof(r->left), "%s", job_name(k + 1));
		snprintf(r->right, sizeof(r->right), level ? "%u" : "-", level);
		r->colour = level ? UI_WHITE : UI_GREY;
		break;
	}
	case STAT_JOB_POINTS: {
		const u8 *j = z->job_points + 0x0C + 6 * (k + 1);
		const struct xi_job_point *p;

		if (g_jp_job) {
			if (k >= job_points_of(g_jp_job, idx))
				break;
			p = &z->job_point[idx[k]];
			snprintf(r->left, sizeof(r->left), "%s",
				 name_in(&g_jp_names, (u16)(2 * p->id)));
			snprintf(r->right, sizeof(r->right), "%u  next %u",
				 p->level, p->next);
			r->colour = p->level ? UI_WHITE : UI_GREY;
			break;
		}
		snprintf(r->left, sizeof(r->left), "%s", job_name(k + 1));
		snprintf(r->right, sizeof(r->right), "%u JP  %u spent",
			 status_word(j, 2), status_word(j, 4));
		break;
	}
	case STAT_MERITS:
		merit_row(k, r);
		break;
	case STAT_UNITY:
		unity_row(k, r);
		break;
	case STAT_EFFECTS:
		our_effect_row(k, r);
		break;
	case STAT_CURRENCIES: {
		const u8 *m = g_currency[k].which == 1 ? z->currency :
							 z->currency2;
		u32 v = 0;

		memcpy(&v, m + g_currency[k].at, g_currency[k].size);
		snprintf(r->left, sizeof(r->left), "%s", g_currency[k].name);
		snprintf(r->right, sizeof(r->right), "%lu", (unsigned long)v);
		break;
	}
	default: {
		int id;
		u16 w;

		if (k >= skills_of(g_stat_page, idx))
			break;
		id = g_skill[idx[k]].id;
		w = id >= FIRST_CRAFT ?
			    status_word(z->skills,
					0xE0 + 2 * (id - FIRST_CRAFT)) :
			    status_word(z->skills, 0x80 + 2 * id);

		snprintf(r->left, sizeof(r->left), "%s", g_skill[idx[k]].name);
		if (id >= FIRST_CRAFT && (w & 31) < 14)
			snprintf(r->right, sizeof(r->right), "%u %s",
				 w >> 5 & 0x3FF, craft_rank[w & 31]);
		else if (id >= FIRST_CRAFT)
			snprintf(r->right, sizeof(r->right), "%u",
				 w >> 5 & 0x3FF);
		else
			snprintf(r->right, sizeof(r->right), "%u%s", w & 0x7FFF,
				 w & 0x8000 ? " capped" : "");
		r->colour = w ? UI_WHITE : UI_GREY;
		break;
	}
	}
}

/* Status's menu, or one of its pages */
static void page_stats(void)
{
	if (g_main == MAIN_STATUS_MENU)
		page_list("Status", "", STAT_PAGES, g_main_at, g_main_top,
			  stat_page_row, "", "A: open  B: back  X: close");
	else if (g_stat_page == STAT_MERITS && g_merit_cat)
		page_list(name_in(&g_merit_names, (u16)(2 * g_merit_cat)), "",
			  stat_rows(), g_main_at, g_main_top, stat_row,
			  "Not sent yet",
			  g_zone.in_mog_house ?
				  "A: raise  Y: lower  B: back  X: close" :
				  "Raise them in a Mog House  B: back");
	else if (g_stat_page == STAT_MERITS)
		page_list(stat_page[g_stat_page], "", stat_rows(), g_main_at,
			  g_main_top, stat_row, "Not sent yet",
			  "A: open  B: back  X: close");
	else if (g_stat_page == STAT_JOB_POINTS && g_jp_job)
		page_list(name_in(&g_jp_names, (u16)(2 * g_jp_job)), "",
			  stat_rows(), g_main_at, g_main_top, stat_row,
			  "None sent yet",
			  g_zone.in_mog_house ?
				  "A: raise  B: back  X: close" :
				  "Raise them in a Mog House  B: back");
	else if (g_stat_page == STAT_JOB_POINTS)
		page_list(stat_page[g_stat_page], "", stat_rows(), g_main_at,
			  g_main_top, stat_row, "Not sent yet",
			  "A: open  B: back  X: close");
	else if (g_stat_page == STAT_EFFECTS)
		page_list(stat_page[g_stat_page], "", stat_rows(), g_main_at,
			  g_main_top, stat_row, "None",
			  "A: cancel  B: back  X: close");
	else if (g_stat_page == STAT_UNITY)
		page_list(g_unity_view == UNITY_INFO ?
				  "Unity Information" :
			  g_unity_view == UNITY_RANKINGS ?
				  "Ranking Information" :
			  g_unity_view == UNITY_LAST_WEEK ?
				  "Ranking Results" :
			  g_unity_view == UNITY_THIS_WEEK ?
				  "Partial Ranking Results" :
				  "Unity",
			  "", stat_rows(), g_main_at, g_main_top, stat_row, "",
			  g_unity_view == UNITY_INFO ?
				  "A: Unity chat on or off  B: back" :
			  g_unity_view >= UNITY_LAST_WEEK ?
				  "B: back  X: close" :
				  "A: open  B: back  X: close");
	else
		page_list(stat_page[g_stat_page], "", stat_rows(), g_main_at,
			  g_main_top, stat_row, "Not sent yet",
			  "B: back  X: close");
}

/* A, Y or B on the Merits page; 1 when it took the press */
static int merits_pad(u32 down)
{
	const struct xi_merit *e = merit_at();
	u16 w = status_word(g_zone.merits, 0x0A);
	int c[64];

	if (g_merit_cat && down & KEY_B) {
		int n = merit_cats(c);

		g_main_at = MERIT_HEAD;
		g_main_top = 0;
		for (int i = 0; i < n; ++i)
			if (c[i] == g_merit_cat)
				g_main_at = MERIT_HEAD + i;
		g_merit_cat = 0;
		list_move(0, stat_rows(), PAGE_ROWS, &g_main_at, &g_main_top);
		return 1;
	}
	if (e && g_zone.in_mog_house && down & (KEY_A | KEY_Y)) {
		xi_zone_merit(&g_zone, e->id, !!(down & KEY_A));
		return 1;
	}
	if (g_merit_cat || !(down & KEY_A))
		return 0;
	if (g_main_at == 2 && w & 0x2000)
		xi_zone_merit_mode(&g_zone, !(w & 0x8000));
	if (g_main_at >= MERIT_HEAD && g_main_at - MERIT_HEAD < merit_cats(c)) {
		g_merit_cat = c[g_main_at - MERIT_HEAD];
		g_main_at = g_main_top = 0;
	}
	return 1;
}

/* A or B on the Job Points page; 1 when it took the press */
static int job_points_pad(u32 down)
{
	const struct xi_job_point *p = jp_at();

	if (g_jp_job && down & KEY_B) {
		g_main_at = g_jp_job - 1;
		g_main_top = 0;
		g_jp_job = 0;
		list_move(0, stat_rows(), PAGE_ROWS, &g_main_at, &g_main_top);
		return 1;
	}
	if (!(down & KEY_A))
		return 0;
	if (p && g_zone.in_mog_house)
		xi_zone_job_point(&g_zone, p->id);
	if (!g_jp_job) {
		g_jp_job = g_main_at + 1;
		g_main_at = g_main_top = 0;
	}
	return 1;
}

static void hotbar_copy_out(void);

/*
 * Status's "Copy for offline": saves us for the offline card's server
 * page (charcopy.h). The currencies come only when asked, so the first
 * press without them asks, and the next saves with whatever came.
 */
static void copy_for_offline(void)
{
	static int asked;
	char line[120];

	if (!g_zone.currency[0] && !asked) {
		asked = 1;
		xi_zone_ask(&g_zone, 0x10F);
		xi_zone_ask(&g_zone, 0x115);
		say_long("Getting the currencies. Press A again to save.");
		return;
	}
	if (charcopy_save(&g_zone, line, sizeof(line)))
		hotbar_copy_out();
	say_long(line);
}

static void stats_pad(u32 down)
{
	if (g_main == MAIN_STAT_ROWS && g_stat_page == STAT_MERITS &&
	    merits_pad(down))
		return;
	if (g_main == MAIN_STAT_ROWS && g_stat_page == STAT_JOB_POINTS &&
	    job_points_pad(down))
		return;
	if (g_main == MAIN_STAT_ROWS && g_stat_page == STAT_UNITY &&
	    unity_pad(down))
		return;
	if (g_main == MAIN_STAT_ROWS && g_stat_page == STAT_EFFECTS &&
	    down & KEY_A) {
		cancel_effect(g_main_at);
		return;
	}
	if (down & KEY_A && g_main == MAIN_STATUS_MENU &&
	    g_main_at == STAT_COPY) {
		copy_for_offline();
		return;
	}
	if (down & KEY_A && g_main == MAIN_STATUS_MENU) {
		g_stat_page = g_main_at;
		g_merit_cat = g_jp_job = 0;
		if (g_stat_page == STAT_JOB_POINTS)
			xi_zone_ask(&g_zone, 0x0C0);
		page_leave();
		if (g_stat_page == STAT_PROFILE) {
			page_enter(MAIN_STATUS);
			return;
		}
		if (g_stat_page == STAT_CURRENCIES) {
			xi_zone_ask(&g_zone, 0x10F);
			xi_zone_ask(&g_zone, 0x115);
		}
		if (g_stat_page == STAT_UNITY) {
			g_unity_view = UNITY_MENU;
			xi_zone_unity_ask(&g_zone, 0);
		}
		page_enter(MAIN_STAT_ROWS);
		g_main_at = g_main_top = 0;
	} else if (down & KEY_B) {
		page_leave();
		page_enter(g_main == MAIN_STAT_ROWS ? MAIN_STATUS_MENU :
						      MAIN_TOP);
	}
}

/*
 * The quest and mission logs (0x056) and the key items (0x055), named
 * from tools/quests3ds.py's logs/ and keyitems.bin. A log's page is a
 * list of rows, each a quest or mission under way or done, or a key
 * item; A on one shows what the log says of it.
 */
#define QUEST_AREAS 11
#define LOG_FILES 31
#define MISSION_FILE 16 /* the nations' missions' file, then the others' */
#define KEY_FILE 255 /* a key item's row */
#define LOG_ROWS 640
enum { ROW_NOW = 1, ROW_DONE };
static const char *const quest_area[QUEST_AREAS] = {
	"San d'Oria",  "Bastok",   "Windurst",	 "Jeuno",
	"Other Areas", "Outlands", "Aht Urhgan", "Crystal War",
	"Abyssea",     "Adoulin",  "Coalition",
};
enum {
	MIS_NATION,
	MIS_ZILART,
	MIS_PROMATHIA,
	MIS_AHT_URHGAN,
	MIS_ASSAULT,
	MIS_GODDESS,
	MIS_CAMPAIGN,
	MIS_ADDONS,
	MIS_ADOULIN,
	MIS_RHAPSODIES,
	MISSION_KINDS
};
static const char *const mission_kind[MISSION_KINDS] = {
	"Nation",
	"Rise of the Zilart",
	"Chains of Promathia",
	"Treasures of Aht Urhgan",
	"Assault",
	"Wings of the Goddess",
	"Campaign",
	"Add-ons",
	"Seekers of Adoulin",
	"Rhapsodies of Vana'diel",
};
static struct names g_log_names[LOG_FILES], g_log_texts[LOG_FILES];
static struct log_row {
	u8 file, state;
	u16 id;
} g_log_row[LOG_ROWS];
static int g_nlog_rows, g_log_back = MAIN_TOP;
static char g_log_title[40];
static int wrap(const char *s, float w, int *start, int *len, int max);

static const struct names *log_names(int file, int texts)
{
	static u8 tried[LOG_FILES];
	char path[48];

	if (file == KEY_FILE)
		return texts ? NULL : &g_key_item_names;
	if (file >= LOG_FILES)
		return NULL;
	if (!tried[file]) {
		tried[file] = 1;
		data_path(path, sizeof(path), "logs/%d.bin", file);
		load_names(&g_log_names[file], path);
		data_path(path, sizeof(path), "logs/%dd.bin", file);
		load_names(&g_log_texts[file], path);
	}
	return texts ? &g_log_texts[file] : &g_log_names[file];
}

static int log_bit(int log, int k)
{
	return log >= 0 && log < XI_LOGS && k >= 0 && k < 256 &&
	       g_zone.log[log][k >> 3] >> (k & 7) & 1;
}

static u32 log_word(const u8 *p, int at)
{
	u32 v;

	memcpy(&v, p + at, 4);
	return v;
}

/* a quest area's logs: those under way and those done */
static void quest_logs(int area, int *now, int *done)
{
	*now = area < 8 ? XI_LOG_QUESTS + area : 28 + 2 * (area - 8);
	*done = area < 8 ? XI_LOG_DONE + area : *now + 1;
}

static void log_add(int file, u32 id, int state)
{
	struct log_row *r;

	if (g_nlog_rows == LOG_ROWS || id > 0xFFFF)
		return;
	r = &g_log_row[g_nlog_rows++];
	r->file = (u8)file;
	r->id = (u16)id;
	r->state = (u8)state;
}

static int quest_count(int area, int done)
{
	int now, fin, n = 0;

	quest_logs(area, &now, &fin);
	for (int k = 0; k < 256; ++k)
		n += log_bit(done ? fin : now, k);
	return n;
}

static void quest_rows(int area)
{
	int now, done;

	quest_logs(area, &now, &done);
	g_nlog_rows = 0;
	for (int k = 0; k < 256; ++k)
		if (log_bit(now, k))
			log_add(area, k, ROW_NOW);
	for (int k = 0; k < 256; ++k)
		if (log_bit(done, k))
			log_add(area, k, ROW_DONE);
	snprintf(g_log_title, sizeof(g_log_title), "%s", quest_area[area]);
}

/* those of log done from bit first, count of them, numbered from 0 */
static void mission_done(int file, int log, int first, int count)
{
	for (int k = 0; k < count; ++k)
		if (log_bit(log, first + k))
			log_add(file, k, ROW_DONE);
}

/*
 * A story's missions: the one we are on (the 0xFFFF log, or Aht Urhgan's
 * quests under way from +16 for its, the Goddess's, Assault's and the
 * Campaign's), then those done
 */
static void mission_rows(int kind)
{
	const u8 *m = g_zone.missions, *t = g_zone.log[XI_LOG_QUESTS + 6];
	u32 nation = log_word(m, 0), addons = m[20] | m[21] << 8;

	g_nlog_rows = 0;
	switch (kind) {
	case MIS_NATION:
		if (nation < 3) {
			log_add(MISSION_FILE + nation, log_word(m, 4), ROW_NOW);
			mission_done(MISSION_FILE + nation,
				     XI_LOG_MISSIONS_DONE, nation * 64, 64);
		}
		break;
	case MIS_ZILART:
		log_add(MISSION_FILE + 3, log_word(m, 8), ROW_NOW);
		mission_done(MISSION_FILE + 3, XI_LOG_MISSIONS_DONE, 192, 64);
		break;
	case MIS_PROMATHIA:
		log_add(MISSION_FILE + 4, log_word(m, 12), ROW_NOW);
		break;
	case MIS_AHT_URHGAN:
		log_add(MISSION_FILE + 5, log_word(t, 20), ROW_NOW);
		mission_done(MISSION_FILE + 5, XI_LOG_MISSIONS_DONE2, 0, 64);
		break;
	case MIS_ASSAULT:
		log_add(MISSION_FILE + 7, log_word(t, 16), ROW_NOW);
		mission_done(MISSION_FILE + 7, XI_LOG_DONE + 6, 128, 128);
		break;
	case MIS_GODDESS:
		log_add(MISSION_FILE + 6, log_word(t, 24), ROW_NOW);
		mission_done(MISSION_FILE + 6, XI_LOG_MISSIONS_DONE2, 64, 64);
		break;
	case MIS_CAMPAIGN:
		log_add(MISSION_FILE + 8, log_word(t, 28), ROW_NOW);
		break;
	case MIS_ADDONS:
		log_add(MISSION_FILE + 9, addons & 15, ROW_NOW);
		log_add(MISSION_FILE + 10, addons >> 4 & 15, ROW_NOW);
		log_add(MISSION_FILE + 11, addons >> 8 & 15, ROW_NOW);
		break;
	case MIS_ADOULIN:
		log_add(MISSION_FILE + 12, log_word(m, 24), ROW_NOW);
		break;
	default:
		log_add(MISSION_FILE + 13, log_word(m, 28), ROW_NOW);
		break;
	}
	snprintf(g_log_title, sizeof(g_log_title), "%s", mission_kind[kind]);
}

static void key_item_rows(void)
{
	g_nlog_rows = 0;
	for (int t = 0; t < XI_KEY_TABLES; ++t)
		for (int k = 0; k < 512; ++k)
			if (g_zone.key_items[t][k >> 3] >> (k & 7) & 1)
				log_add(KEY_FILE, t * 512 + k, ROW_NOW);
	snprintf(g_log_title, sizeof(g_log_title), "Key Items");
	g_log_back = MAIN_TOP;
}

static const char *log_name(const struct log_row *r)
{
	const struct names *t = log_names(r->file, 0);
	const char *s = t ? name_in(t, r->id) : "?";

	return *s == '+' ? s + 1 : s;
}

static void quest_area_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s", quest_area[k]);
	snprintf(r->right, sizeof(r->right), "%d / %d", quest_count(k, 0),
		 quest_count(k, 1));
}

static void mission_kind_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s", mission_kind[k]);
}

static void log_row(int k, struct row *r)
{
	const struct log_row *w = &g_log_row[k];

	snprintf(r->left, sizeof(r->left), "%s", log_name(w));
	if (w->file != KEY_FILE)
		snprintf(r->right, sizeof(r->right), "%s",
			 w->state == ROW_DONE ? "Done" : "Current");
	r->colour = w->state == ROW_DONE ? UI_GREY : UI_WHITE;
}

/*
 * A page of text: a heading in gold, then s's lines (broken at its
 * newlines) wrapped to the window
 */
static void page_text(const char *title, const char *corner, const char *head,
		      const char *s)
{
	float y = LIST_Y + 6;
	char line[160];

	backdrop(title, corner);
	ui_frame(LIST_X, LIST_Y, LIST_W, PAGE_ROWS * ROW_H + 8, 1.0f, 1);
	ui_print(LIST_X + 10, y, head, UI_GOLD);
	y += ROW_H;
	while (*s && strcmp(s, "?") && y < LIST_Y + PAGE_ROWS * ROW_H) {
		size_t n = strcspn(s, "\n");
		int start[8], len[8], rows;

		snprintf(line, sizeof(line), "%.*s", (int)n, s);
		rows = wrap(line, LIST_W - 24, start, len, 8);
		for (int i = 0; i < rows; ++i, y += 17) {
			char part[160];

			snprintf(part, sizeof(part), "%.*s", len[i],
				 line + start[i]);
			ui_print(LIST_X + 10, y, part, UI_WHITE);
		}
		s += n + (s[n] == '\n');
	}
	ui_print(12, 218, "B: back  X: close", UI_GREY);
	ui_show(1);
}

/* what the log says of the row under the cursor */
static void page_log_text(void)
{
	const struct log_row *w = &g_log_row[g_page_at[MAIN_LOG]];
	const struct names *t = log_names(w->file, 1);

	page_text(g_log_title, w->state == ROW_DONE ? "Done" : "", log_name(w),
		  t ? name_in(t, w->id) : "");
}

/*
 * Region Info's Conquest (0x05E): each region and who holds it, and A
 * for how much each side counts there; and the Current Time, worked out
 * as the game does from Vana'diel's clock (0x00A): 25 times as fast as
 * Earth's, from the year 886, months of 30 days and weeks of 8. The moon
 * goes round in 84 days, full at the start, and new halfway.
 */
static const char *const region_name[XI_REGIONS] = {
	"Ronfaure",
	"Zulkheim",
	"Norvallen",
	"Gustaberg",
	"Derfland",
	"Sarutabaruta",
	"Kolshushu",
	"Aragoneu",
	"Fauregandi",
	"Valdeaunia",
	"Qufim",
	"Li'Telor",
	"Kuzotz",
	"Vollbow",
	"Elshimo Lowlands",
	"Elshimo Uplands",
	"Tu'Lia",
	"Movalpolos",
	"Tavnazian Archipelago",
};
static const char *const side_name[] = { "Neutral", "San d'Oria", "Bastok",
					 "Windurst", "Beastmen" };
static const char *const rank_name[] = { "Minimal", "Minor", "Major",
					 "Dominant" };
#define MOON_DAYS 84
#define MOON_START 38 /* the cycle's day on Vana'diel's day 0 */
static char g_info_title[32], g_info_head[64], g_info_text[256];
static int g_info_back = MAIN_TOP;
static u64 g_time_shown;

static const u8 *region(int k)
{
	return g_zone.conquest + XI_CONQUEST_REGIONS + 4 * k;
}

static void region_row(int k, struct row *r)
{
	u8 owner = region(k)[3];

	snprintf(r->left, sizeof(r->left), "%s", region_name[k]);
	snprintf(r->right, sizeof(r->right), "%s",
		 owner < 5 ? side_name[owner] : "Jeuno");
	r->colour = owner ? UI_WHITE : UI_GREY;
}

static void region_text(int k)
{
	const u8 *r = region(k);
	int n = 0;

	snprintf(g_info_title, sizeof(g_info_title), "Region Info");
	snprintf(g_info_head, sizeof(g_info_head), "%s: %s", region_name[k],
		 r[3] < 5 ? side_name[r[3]] : "Jeuno");
	for (int side = 0; side < 4; ++side)
		n += snprintf(g_info_text + n, sizeof(g_info_text) - n,
			      "%s: %s\n", side_name[side + 1],
			      rank_name[r[2] >> (2 * side) & 3]);
}

static void page_regions(void)
{
	char corner[32] = "", keys[64];
	u32 points;

	memcpy(&points, g_zone.conquest + 0x8C, 4);
	if (g_zone.conquests)
		snprintf(corner, sizeof(corner), "Tally in %u days",
			 g_zone.conquest[0x88]);
	snprintf(keys, sizeof(keys), "%lu conquest points  A: influence",
		 (unsigned long)points);
	page_list("Region Info", corner, g_zone.conquests ? XI_REGIONS : 0,
		  g_main_at, g_main_top, region_row, "Not sent yet", keys);
}

static void time_text(void)
{
	static const char *const day[] = { "Firesday",	"Earthsday",
					   "Watersday", "Windsday",
					   "Iceday",	"Lightningday",
					   "Lightsday", "Darksday" };
	static const char *const month[] = { "Jan", "Feb", "Mar", "Apr",
					     "May", "Jun", "Jul", "Aug",
					     "Sep", "Oct", "Nov", "Dec" };
	double s = vana_now();
	u64 minutes = (u64)(s * 25.0 / 60.0), days = minutes / 1440;
	int moon = (int)((days + MOON_START) % MOON_DAYS);
	int full = (int)((abs(42 - moon) * 100 + 21) / 42);
	const char *phase = full >= 90 ? "Full Moon" :
			    full >= 57 ? "Gibbous" :
			    full >= 40 ? "Quarter" :
			    full >= 11 ? "Crescent" :
					 "New Moon";
	time_t now = time(NULL);
	struct tm *e = gmtime(&now);
	int n;

	snprintf(g_info_title, sizeof(g_info_title), "Current Time");
	snprintf(g_info_head, sizeof(g_info_head), "%u/%u/%u, %s, %02u:%02u",
		 (unsigned int)(days % 360 / 30 + 1),
		 (unsigned int)(days % 30 + 1),
		 (unsigned int)(886 + days / 360), day[days % 8],
		 (unsigned int)(minutes % 1440 / 60),
		 (unsigned int)(minutes % 60));
	n = snprintf(g_info_text, sizeof(g_info_text), "%s%s (%d%%)\n",
		     full >= 11 && full < 90 ?
			     (moon < 42 ? "Waning " : "Waxing ") :
			     "",
		     phase, full);
	if (!g_zone.vana_ms)
		n = snprintf(g_info_text, sizeof(g_info_text),
			     "Not sent yet\n");
	if (e)
		snprintf(g_info_text + n, sizeof(g_info_text) - n,
			 "\nEarth: %s. %d, %d %02d:%02d:%02d", month[e->tm_mon],
			 e->tm_mday, 1900 + e->tm_year, e->tm_hour, e->tm_min,
			 e->tm_sec);
}

/* the rows of the log pages, for the D-pad and a touch */
static int log_page_rows(void)
{
	return g_main == MAIN_SCAN	  ? g_zone.nscan :
	       g_main == MAIN_BAZAAR	  ? bazaar_rows() :
	       g_main == MAIN_SETS	  ? SETS + 1 :
	       g_main == MAIN_SEA	  ? g_nsea :
	       g_main == MAIN_MOUNTS	  ? mount_count() :
	       g_main == MAIN_BLACK	  ? g_zone.nblack :
	       pf_page(g_main)		  ? pf_rows() :
	       g_main == MAIN_QUESTS	  ? QUEST_AREAS :
	       g_main == MAIN_MISSIONS	  ? MISSION_KINDS :
	       g_main == MAIN_LOG	  ? g_nlog_rows :
	       g_main == MAIN_REGIONS	  ? XI_REGIONS :
	       g_main == MAIN_STATUS_MENU ? STAT_PAGES :
	       g_main == MAIN_STAT_ROWS	  ? stat_rows() :
	       g_main == MAIN_SYNTH	  ? synth_rows() :
	       g_main == MAIN_EMOTE	  ? emote_count() :
	       g_main == MAIN_CONFIG	  ? cfg_rows() :
	       hotbar_page(g_main)	  ? hotbar_rows() :
					    0;
}

static void page_logs(void)
{
	if (g_main == MAIN_QUESTS)
		page_list("Quests", "", QUEST_AREAS, g_main_at, g_main_top,
			  quest_area_row, "", "A: open  B: back  X: close");
	else if (g_main == MAIN_MISSIONS)
		page_list("Missions", "", MISSION_KINDS, g_main_at, g_main_top,
			  mission_kind_row, "", "A: open  B: back  X: close");
	else if (g_main == MAIN_LOG)
		page_list(g_log_title, "", g_nlog_rows, g_main_at, g_main_top,
			  log_row, g_zone.logs ? "None" : "Not sent yet",
			  "A: read  B: back  X: close");
	else if (g_main == MAIN_REGIONS)
		page_regions();
	else if (g_main == MAIN_INFO_TEXT)
		page_text(g_info_title, "", g_info_head, g_info_text);
	else
		page_log_text();
}

/* A and B on the log pages */
static void log_pad(u32 down)
{
	if (down & KEY_A && g_main == MAIN_QUESTS) {
		quest_rows(g_main_at);
		g_log_back = MAIN_QUESTS;
	} else if (down & KEY_A && g_main == MAIN_MISSIONS) {
		mission_rows(g_main_at);
		g_log_back = MAIN_MISSIONS;
	} else if (down & KEY_A && g_main == MAIN_LOG &&
		   g_main_at < g_nlog_rows &&
		   g_log_row[g_main_at].file != KEY_FILE) {
		page_leave();
		page_enter(MAIN_LOG_TEXT);
		return;
	} else if (down & KEY_A && g_main == MAIN_REGIONS && g_zone.conquests) {
		region_text(g_main_at);
		page_leave();
		page_enter(MAIN_INFO_TEXT);
		g_info_back = MAIN_REGIONS;
		return;
	} else if (down & KEY_B) {
		page_leave();
		page_enter(g_main == MAIN_LOG_TEXT  ? MAIN_LOG :
			   g_main == MAIN_LOG	    ? g_log_back :
			   g_main == MAIN_INFO_TEXT ? g_info_back :
						      MAIN_TOP);
		g_info_back = MAIN_TOP;
		return;
	} else {
		return;
	}
	page_leave();
	page_enter(MAIN_LOG);
	g_main_at = g_main_top = 0;
}

/*
 * Chronicle's pages (chronicle.c, tools/chronicle3ds.py), for Quests and
 * Missions when chronicle.bin is on the card: a tab's areas, each with
 * how much of it is done and a bar, then what is under way; an area's
 * entries, under way first, then those not started, then those done; and
 * an entry's guide, scrolled with the D-pad. Y turns the home page's tab
 * and an area's filter.
 */
#define CHR_PATH DATA_FILE("chronicle.bin")
#define CHR_ROWS 2048
#define CHR_NOWS 256
#define CHR_PAGES DATA_FILE("chronicle_pages.bin")
#define CHR_LINES 4000
#define CHR_PAGE_W (LIST_W - 30)
#define CHR_ICON_W 17.0f /* an item's icon in a line, and a gap */
#define CHR_LINE_H 17
#define CHR_SEEN ((PAGE_ROWS * ROW_H - 8) / CHR_LINE_H)
#define CHR_NOW_COLOUR 0x80D8FFFFu
enum {
	CHR_ALL,
	CHR_SHOW_NOW,
	CHR_SHOW_NOT,
	CHR_SHOW_DONE,
	CHR_SHOW_HIDDEN,
	CHR_FILTERS
};
static const char *const g_chr_filter[CHR_FILTERS] = {
	"All", "Under way", "Not started", "Done", "Hidden",
};
static const char *const g_chr_said[] = { "Not started", "Under way", "Done",
					  "Can no longer be done" };
static int g_chr_kind, g_chr_area, g_chr_show;
static int g_chr_back = MAIN_CHR_HOME; /* where B goes from a guide */
static struct {
	u8 area;
	u16 at;
} g_chr_now[CHR_NOWS];
static int g_chr_nnow;
static u16 g_chr_rows[CHR_ROWS];
/*
 * An entry by kind, area and number: the guide's links (its page's "L"
 * line), the guide shown, and those followed to it, for B
 */
#define CHR_LINKS 64
#define CHR_HISTORY 8
struct chr_to {
	u8 kind, which;
	u16 id;
};
static struct chr_to g_chr_link[CHR_LINKS], g_chr_here, g_chr_hist[CHR_HISTORY];
static int g_chr_nlinks, g_chr_nhist;
/*
 * The zones the guide's page shows a map of (its "M" lines, which map,
 * 1 the first) and links to (its "Z" line, 0), after its links
 */
#define CHR_MAPS 32
static struct {
	char zone[40];
	u8 number;
} g_chr_map[CHR_MAPS];
static int g_chr_nmaps;
/*
 * Entries we pinned as what we are on (shown on the top screen with their
 * next step) and those we hid from the lists: ours alone, the server is
 * not told. Kept for each character in NOTES_DIR/<its id>.chr: how many
 * pinned and hidden (16 bits each), then each as a struct chr_to.
 */
#define CHR_PINS 3
#define CHR_HIDES 512
static struct chr_to g_chr_pin[CHR_PINS], g_chr_hide[CHR_HIDES];
static int g_chr_pins_off; /* the Main tab's Pin button hid them */
static int g_chr_npins, g_chr_nhides;
static u32 g_chr_kept_of = 0xFFFFFFFFu;

static void chr_kept_path(char *path, size_t size)
{
	snprintf(path, size, NOTES_DIR "/%lu.chr",
		 (unsigned long)(g_zone.login ? g_zone.login->character : 0));
}

static void chr_kept_load(void)
{
	u32 who = g_zone.login ? g_zone.login->character : 0;
	char path[64];
	size_t size = 0;
	u8 *f;
	u16 n[2];

	if (who == g_chr_kept_of)
		return;
	g_chr_kept_of = who;
	g_chr_npins = g_chr_nhides = 0;
	chr_kept_path(path, sizeof(path));
	f = read_all(path, &size, 0);
	if (f && size >= 4) {
		memcpy(n, f, 4);
		if (n[0] <= CHR_PINS && n[1] <= CHR_HIDES &&
		    4 + (n[0] + n[1]) * sizeof(struct chr_to) <= size) {
			g_chr_npins = n[0];
			g_chr_nhides = n[1];
			memcpy(g_chr_pin, f + 4, n[0] * sizeof(struct chr_to));
			memcpy(g_chr_hide, f + 4 + n[0] * sizeof(struct chr_to),
			       n[1] * sizeof(struct chr_to));
		}
	}
	free(f);
}

static void chr_kept_save(void)
{
	u16 n[2] = { (u16)g_chr_npins, (u16)g_chr_nhides };
	char path[64];
	FILE *f;

	mkdir(NOTES_DIR, 0777);
	chr_kept_path(path, sizeof(path));
	f = fopen(path, "wb");
	if (!f)
		return;
	fwrite(n, 4, 1, f);
	fwrite(g_chr_pin, sizeof(struct chr_to), g_chr_npins, f);
	fwrite(g_chr_hide, sizeof(struct chr_to), g_chr_nhides, f);
	fclose(f);
}

/* where to is in list (n long), or -1 */
static int chr_find_to(const struct chr_to *list, int n, int kind, int which,
		       u16 id)
{
	for (int i = 0; i < n; ++i)
		if (list[i].kind == kind && list[i].which == which &&
		    list[i].id == id)
			return i;
	return -1;
}

static int chr_hidden(int kind, int which, u16 id)
{
	chr_kept_load();
	return chr_find_to(g_chr_hide, g_chr_nhides, kind, which, id) >= 0;
}

/* to in or out of list (n long, at most most): 1 when it is in now */
static int chr_toggle(struct chr_to *list, int *n, int most, struct chr_to to)
{
	int at = chr_find_to(list, *n, to.kind, to.which, to.id);

	if (at >= 0) {
		memmove(list + at, list + at + 1,
			sizeof(*list) * (*n - at - 1));
		--*n;
	} else if (*n < most) {
		list[(*n)++] = to;
	} else {
		/* a pin past the last takes the oldest's place */
		memmove(list, list + 1, sizeof(*list) * (most - 1));
		list[most - 1] = to;
	}
	chr_kept_save();
	return at < 0;
}
static int g_chr_nrows;
/*
 * Chronicle's crests (tools/chronicle3ds.py's chronicle_crests.bin): a
 * cell for each story and quest area, and the Records', 0xFF none
 */
#define CHR_CRESTS DATA_FILE("chronicle_crests.bin")
static C3D_Tex g_crest_tex;
static u8 g_crest_cell[33];

static void crests_load(void)
{
	size_t size = 0;
	u8 *f = read_all(CHR_CRESTS, &size, 0);
	u16 w, h;

	if (!f || size < 48 || memcmp(f, "XC3K0001", 8)) {
		free(f);
		return;
	}
	memcpy(&w, f + 8, 2);
	memcpy(&h, f + 10, 2);
	if (size >= 52u + 2u * w * h &&
	    C3D_TexInit(&g_crest_tex, w, h, GPU_RGBA4)) {
		memcpy(g_crest_tex.data, f + 52, 2u * w * h);
		C3D_TexFlush(&g_crest_tex);
		C3D_TexSetFilter(&g_crest_tex, GPU_LINEAR, GPU_LINEAR);
		ui_texture("crests", &g_crest_tex, w, h);
		memcpy(g_crest_cell, f + 12, sizeof(g_crest_cell));
	}
	free(f);
}

/* a row's crest for kind's area k (k 32: the Records'), 0 none */
static u8 chr_crest(int kind, int k)
{
	int at = k == 32 ? 32 : 16 * kind + k;

	return at < 33 && g_crest_cell[at] != 0xFF ?
		       (u8)(g_crest_cell[at] + 1) :
		       0;
}

static int chr_ready(void)
{
	if (!chr_loaded() && chr_load(CHR_PATH)) {
		memset(g_crest_cell, 0xFF, sizeof(g_crest_cell));
		crests_load();
		chr_short_load(DATA_FILE("chronicle_short.bin"));
		way_ready();
	}
	return chr_loaded();
}

static void way_ready(void)
{
	static int loaded;

	if (loaded)
		return;
	loaded = 1;
	way_load(DATA_FILE("way.bin"));
	way_places_load(DATA_FILE("places.bin"));
}

/* an area list's search: what is typed, and the keyboard open for it */
static char g_chr_query[40];
static int g_chr_searching;

/* whether name has query in it, case aside */
static int chr_matches(const char *name)
{
	size_t n = strlen(g_chr_query);

	for (; *name; ++name)
		if (!strncasecmp(name, g_chr_query, n))
			return 1;
	return !n;
}

/*
 * The step tracker, from sign-in: what the game shows us is kept even
 * while no page of Chronicle's is open
 */
#define CHR_STEPS DATA_FILE("chronicle_steps.bin")
static void chr_watch(void)
{
	static int tried;
	static u32 zone_ins;

	if (!g_zone.login)
		return;
	if (!tried) {
		tried = 1;
		if (chr_ready())
			prog_load(CHR_STEPS);
	}
	if (g_zone.zone_ins != zone_ins) {
		zone_ins = g_zone.zone_ins;
		prog_zonein(g_zone.zone, g_zone.zonein_event);
	}
	prog_tick(&g_zone);
}

static int percent(int part, int whole)
{
	return whole ? part * 100 / whole : 0;
}

/* what is under way in the tab's areas, for the home page */
static void chr_find_now(void)
{
	g_chr_nnow = 0;
	for (int k = 0; k < chr_areas(g_chr_kind); ++k) {
		const struct chr_area *a = chr_area(g_chr_kind, k);

		for (int i = 0; i < a->n && g_chr_nnow < CHR_NOWS; ++i) {
			const struct chr_entry *e = chr_entry(a, i);

			if (!(e->flags & CHR_FLAG_HIDDEN) &&
			    !chr_hidden(g_chr_kind, k, e->id) &&
			    chr_status(&g_zone, a, e) == CHR_NOW) {
				g_chr_now[g_chr_nnow].area = (u8)k;
				g_chr_now[g_chr_nnow++].at = (u16)i;
			}
		}
	}
}

static int chr_home_rows(void)
{
	return chr_areas(g_chr_kind) + (g_chr_nnow ? 1 + g_chr_nnow : 0);
}

#define CHR_STEPS_MOST 96

/* a row's right: what is said, then its steps done of those there are */
static void chr_right(struct row *r, const struct chr_area *a,
		      const struct chr_entry *e, const char *said)
{
	struct prog_sum sum;

	if (prog_steps(&g_zone, a, e, NULL, 0, &sum) && sum.total)
		snprintf(r->right, sizeof(r->right), "%s %d/%d", said, sum.done,
			 sum.total);
	else
		snprintf(r->right, sizeof(r->right), "%s", said);
}

static void chr_home_row(int k, struct row *r)
{
	int n = chr_areas(g_chr_kind), done, now, total;

	if (k < n) {
		const struct chr_area *a = chr_area(g_chr_kind, k);

		chr_count(&g_zone, a, &done, &now, &total);
		snprintf(r->left, sizeof(r->left), "%s", chr_text(a->name));
		snprintf(r->right, sizeof(r->right), "%d/%d  %d%%", done, total,
			 percent(done, total));
		r->bar = (u8)(1 + percent(done, total));
		r->crest = chr_crest(g_chr_kind, k);
	} else if (k == n) {
		snprintf(r->left, sizeof(r->left), "In progress");
		r->colour = UI_GREY;
	} else {
		const struct chr_area *a =
			chr_area(g_chr_kind, g_chr_now[k - n - 1].area);
		const struct chr_entry *e =
			chr_entry(a, g_chr_now[k - n - 1].at);

		snprintf(r->left, sizeof(r->left), "%s", chr_text(e->name));
		chr_right(r, a, e,
			  *chr_text(e->code) ? chr_text(e->code) :
					       chr_text(a->name));
		r->colour = CHR_NOW_COLOUR;
	}
}

/* a name as zones are matched by: lower case, letters and digits */
static void folded(const char *s, char *out, size_t size)
{
	size_t n = 0;

	for (; *s && n + 1 < size; ++s)
		if ((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9'))
			out[n++] = *s;
		else if (*s >= 'A' && *s <= 'Z')
			out[n++] = (char)(*s - 'A' + 'a');
	out[n] = 0;
}

/* the zone named name (as the game names it), or -1 */
static int zone_named(const char *name)
{
	char want[48], have[48];

	folded(name, want, sizeof(want));
	for (int z = 0; z < 1024; ++z) {
		folded(map_zone_name((u16)z), have, sizeof(have));
		if (have[0] && !strcmp(want, have))
			return z;
	}
	return -1;
}

static void set_tab(int tab);

/*
 * The game's map of the guide's map k: on the Map tab, B back to the
 * guide. The page's map 2 is the zone's second, when it has one.
 */
static void chr_open_map(int k)
{
	int zone = zone_named(g_chr_map[k].zone);
	int number = g_chr_map[k].number ? g_chr_map[k].number - 1 : 0;

	if (zone < 0 || !game_map((u16)zone, 0))
		return;
	if (!game_map((u16)zone, (u8)number))
		number = 0;
	g_gmap_zone = zone;
	g_gmap_pick = number;
	g_gmap_follow = 1;
	g_gmap_list = 0;
	g_gmap_mode = 0;
	page_leave();
	page_enter(MAIN_CHR_GUIDE);
	shut_main();
	set_tab(TAB_MAP);
	g_map_from_guide = 1;
}

/*
 * The markers events set, and the map they open: it is shown on the Map
 * tab once the event is over, so that it covers no line of the event.
 */
static void event_map(void)
{
	static int zone, number;
	struct ev_marker m;

	while (ev_marker(&m)) {
		int k = 0;

		while (k < g_nmarkers && (g_markers[k].zone != m.zone ||
					  strcmp(g_markers[k].name, m.name)))
			++k;
		if (k == EVENT_MARKERS)
			k = 0;
		else if (k == g_nmarkers)
			++g_nmarkers;
		g_markers[k] = m;
	}
	ev_map(&zone, &number);
	if (!zone || ev_state() != EV_OFF)
		return;
	if (game_map((u16)zone, (u8)number) || game_map((u16)zone, 0)) {
		g_gmap_zone = zone;
		g_gmap_pick = game_map((u16)zone, (u8)number) ? number : 0;
		g_gmap_follow = 1;
		g_gmap_list = 0;
		g_gmap_mode = 0;
		set_tab(TAB_MAP);
	}
	zone = 0;
}

/* one of the guide's links: the entry's name and where it is */
static void chr_link_row(int k, struct row *r)
{
	const struct chr_to *to = &g_chr_link[k < CHR_LINKS ? k : 0];
	const struct chr_area *a;

	if (k >= g_chr_nlinks) {
		int m = k - g_chr_nlinks;

		snprintf(r->left, sizeof(r->left), "Map: %s",
			 g_chr_map[m].zone);
		if (g_chr_map[m].number > 1)
			snprintf(r->right, sizeof(r->right), "%u",
				 g_chr_map[m].number);
		r->colour = zone_named(g_chr_map[m].zone) >= 0 ? 0x8CE296FFu :
								 UI_GREY;
		return;
	}
	a = chr_area(to->kind, to->which);

	snprintf(r->left, sizeof(r->left), "?");
	for (int i = 0; a && i < a->n; ++i) {
		const struct chr_entry *e = chr_entry(a, i);

		if (e->id != to->id)
			continue;
		snprintf(r->left, sizeof(r->left), "%s", chr_text(e->name));
		/* a mission's story is long: its code alone, when it has one */
		snprintf(r->right, sizeof(r->right), "%s",
			 *chr_text(e->code)	? chr_text(e->code) :
			 to->kind == CHR_QUESTS ? chr_text(a->name) :
						  "");
		r->colour = 0xC4ACFFFFu;
		break;
	}
}

/* the area's entries as Chronicle sorts them, the filter's alone */
static void chr_list(void)
{
	const struct chr_area *a = chr_area(g_chr_kind, g_chr_area);
	static const int order[] = { CHR_NOW, CHR_NOT, CHR_DONE };

	g_chr_nrows = 0;
	for (int o = 0; o < 3; ++o) {
		if (g_chr_show != CHR_ALL && g_chr_show != CHR_SHOW_HIDDEN &&
		    g_chr_show != o + 1)
			continue;
		for (int i = 0; a && i < a->n && g_chr_nrows < CHR_ROWS; ++i) {
			const struct chr_entry *e = chr_entry(a, i);
			int hid = chr_hidden(g_chr_kind, g_chr_area, e->id);

			if (!(e->flags & CHR_FLAG_HIDDEN) &&
			    hid == (g_chr_show == CHR_SHOW_HIDDEN) &&
			    chr_matches(chr_text(e->name)) &&
			    chr_status(&g_zone, a, e) == order[o])
				g_chr_rows[g_chr_nrows++] = (u16)i;
		}
	}
}

static void chr_area_row(int k, struct row *r)
{
	const struct chr_area *a = chr_area(g_chr_kind, g_chr_area);
	const struct chr_entry *e = chr_entry(a, g_chr_rows[k]);
	int status = chr_status(&g_zone, a, e);

	snprintf(r->left, sizeof(r->left), "%s", chr_text(e->name));
	if (status == CHR_NOW)
		chr_right(r, a, e,
			  *chr_text(e->code) ? chr_text(e->code) : "Under way");
	else
		snprintf(r->right, sizeof(r->right), "%s",
			 *chr_text(e->code) ? chr_text(e->code) :
			 status == CHR_DONE ? "Done" :
					      "");
	r->colour = status == CHR_NOW  ? CHR_NOW_COLOUR :
		    status == CHR_DONE ? UI_GREY :
					 UI_WHITE;
}

/*
 * The guide's text: its own lines, then the page's, in g_chr_buf, each
 * line a part of it with where it starts on the screen and the colour it
 * starts in. In the text ESC and a letter turn the colour (chr_colour()).
 */
enum { ESC = 0x1b };
struct chr_line {
	u32 at;
	u16 len;
	u8 x, rule, mark; /* mark: a step's STEP_*, 0 none */
	char colour;
};
static struct chr_line g_chr_line[CHR_LINES];
/* each line of the page: the first of the guide's lines it made */
#define CHR_PAGE_LINES 4096
static u16 g_chr_page_line[CHR_PAGE_LINES];
static char *g_chr_buf;
static u32 g_chr_used, g_chr_size;
static int g_chr_nlines, g_chr_top;

/* Chronicle's colours (its ui/kit.lua) by the page's letters */
static u32 chr_colour(char c)
{
	switch (c) {
	case 'n':
		return 0x82CAFFFFu; /* an NPC */
	case 'z':
		return 0x8CE296FFu; /* a zone */
	case 'i':
		return 0xFFCD78FFu; /* an item */
	case 'k':
		return 0xFFD65CFFu; /* a key item */
	case 'm':
		return 0xFF8E82FFu; /* a monster */
	case 'q':
		return 0xC4ACFFFFu; /* a quest or mission */
	case 's':
		return 0x78D6FFFFu; /* a spell */
	case 'p':
		return 0xD6D8E8FFu; /* another page */
	case 'c':
		return 0x76E8E8FFu; /* a place on the map */
	case 'r':
		return 0xFF766AFFu;
	case 'g':
		return 0xE3C36FFFu;
	case 'l':
		return 0xFFE096FFu; /* a field's label */
	case 'd':
		return 0x96A0B2FFu;
	case 'R':
		return 0xFFBA76FFu;
	case 'E':
		return 0x96C8FFFFu;
	default:
		return 0xCDD3DEFFu;
	}
}

/* n bytes of s onto the guide's text */
static void chr_cat(const char *s, u32 n)
{
	if (g_chr_used + n > g_chr_size)
		n = g_chr_size - g_chr_used;
	memcpy(g_chr_buf + g_chr_used, s, n);
	g_chr_used += n;
}

/*
 * The guide's text from at to its end, wrapped into lines from x across,
 * those after the first from hang, in colour first
 */
static void chr_wrap(u32 at, float x, float hang, char colour)
{
	const char *s = g_chr_buf;
	u32 i = at, end = g_chr_used;

	while (i < end && g_chr_nlines < CHR_LINES) {
		float room = CHR_PAGE_W - x, used = 0.0f;
		u32 k = i, space = 0;
		char c = colour, c_space = colour;
		struct chr_line *l = &g_chr_line[g_chr_nlines++];

		while (k < end) {
			float w;

			/* an item's icon: ESC, I and its number in hex */
			if (s[k] == ESC && k + 5 < end && s[k + 1] == 'I') {
				if (used + CHR_ICON_W > room && k > i)
					break;
				used += CHR_ICON_W;
				k += 6;
				continue;
			}
			if (s[k] == ESC && k + 1 < end) {
				c = s[k + 1];
				k += 2;
				continue;
			}
			w = ui_char_width(s[k]);
			if (used + w > room && k > i)
				break;
			if (s[k] == ' ') {
				space = k;
				c_space = c;
			}
			used += w;
			++k;
		}
		if (k < end && space > i) {
			k = space;
			c = c_space;
		}
		l->at = i;
		l->len = (u16)(k - i);
		l->x = (u8)x;
		l->rule = 0;
		l->mark = 0;
		l->colour = colour;
		colour = c;
		for (i = k; i < end && s[i] == ' '; ++i)
			;
		x = hang;
	}
}

/* a line of the guide's own: s (with colour codes) from x */
static void chr_add(const char *s, float x, float hang, char colour)
{
	u32 at = g_chr_used;

	chr_cat(s, strlen(s));
	chr_wrap(at, x, hang, colour);
}

static void chr_blank(int rule)
{
	if (g_chr_nlines < CHR_LINES) {
		struct chr_line *l = &g_chr_line[g_chr_nlines++];

		memset(l, 0, sizeof(*l));
		l->rule = (u8)rule;
	}
}

/* a page's line (tools/chronicle3ds.py says what each kind is) */
static void chr_page_line(const char *s, u32 n)
{
	char kind = s[0];
	int depth = n > 1 ? s[1] - '0' : 0;
	u32 at = g_chr_used;
	float x = 6.0f + 12.0f * depth;
	const char *text = s + 2, *tab;
	u32 len = n > 2 ? n - 2 : 0;

	switch (kind) {
	case 'M':
	case 'Z':
		for (const char *p = text;
		     p < text + len && g_chr_nmaps < CHR_MAPS;) {
			const char *end = memchr(p, kind == 'M' ? '\t' : ';',
						 text + len - p);
			size_t n = end ? (size_t)(end - p) :
					 (size_t)(text + len - p);
			int dup = 0;

			for (int i = 0; i < g_chr_nmaps; ++i)
				dup |= strlen(g_chr_map[i].zone) == n &&
				       !memcmp(g_chr_map[i].zone, p, n) &&
				       (kind == 'Z' ||
					g_chr_map[i].number == atoi(end + 1));
			if (!dup && n < sizeof(g_chr_map[0].zone)) {
				memcpy(g_chr_map[g_chr_nmaps].zone, p, n);
				g_chr_map[g_chr_nmaps].zone[n] = 0;
				g_chr_map[g_chr_nmaps++].number =
					kind == 'M' && end ? (u8)atoi(end + 1) :
							     0;
			}
			if (kind == 'M' || !end)
				break;
			p = end + 1;
		}
		if (kind == 'Z')
			return;
		chr_cat("[Map: ", 6);
		chr_cat(text, (u32)strcspn(text, "\t"));
		chr_cat("]  Y: links", 11);
		chr_wrap(at, 0, 10, 'z');
		return;
	case 'L':
		g_chr_nlinks = 0;
		for (const char *p = text;
		     p < text + len && g_chr_nlinks < CHR_LINKS;) {
			unsigned int k, w, id;

			if (sscanf(p, "%u,%u,%u", &k, &w, &id) == 3) {
				g_chr_link[g_chr_nlinks].kind = (u8)k;
				g_chr_link[g_chr_nlinks].which = (u8)w;
				g_chr_link[g_chr_nlinks++].id = (u16)id;
			}
			p = memchr(p, ';', text + len - p);
			if (!p)
				break;
			++p;
		}
		return;
	case 'h':
	case 'T':
	case 'x':
		if (g_chr_nlines)
			chr_blank(0);
		chr_cat(kind == 'T' ? "== " :
			kind == 'x' ? "[ " :
				      "",
			3 * (kind != 'h'));
		chr_cat(text, len);
		chr_cat(kind == 'T' ? " ==" : " ]",
			3 * (kind == 'T') + 2 * (kind == 'x'));
		chr_wrap(at, 0, 0, 'g');
		return;
	case 'b':
		chr_cat("- ", 2);
		chr_cat(text, len);
		chr_wrap(at, x, x + ui_print_width("- "), 't');
		return;
	case 'o':
		chr_cat(text, len);
		chr_wrap(at, x, x + ui_print_width("1. "), 't');
		return;
	case 'k':
		tab = memchr(text, '\t', len);
		if (!tab)
			break;
		chr_cat("\x1bl", 2);
		chr_cat(text, (u32)(tab - text));
		chr_cat(": \x1bt", 4);
		chr_cat(tab + 1, len - (u32)(tab - text) - 1);
		chr_wrap(at, 0, 10, 'l');
		return;
	case 't':
	case 'u':
		for (u32 i = 0; i < len; ++i)
			if (text[i] == '\t')
				chr_cat(" | ", 3);
			else
				chr_cat(text + i, 1);
		chr_wrap(at, 0, 10, kind == 'u' ? 'g' : 't');
		return;
	case 'f':
		chr_cat("[Picture: ", 10);
		chr_cat(text, len);
		chr_cat("]", 1);
		chr_wrap(at, 0, 10, 'd');
		return;
	case 'r':
		chr_blank(1);
		return;
	case 's':
		chr_cat(text, len);
		chr_wrap(at, 0, 0, 'l');
		return;
	}
	chr_cat(text, len);
	chr_wrap(at, 0, 0, 't');
}

/* a labelled line of the entry's own, when there is something to say */
static void chr_field(const char *label, const char *s)
{
	char line[512];

	if (!*s)
		return;
	snprintf(line, sizeof(line), "\x1bl%s: \x1bt%s", label, s);
	chr_add(line, 0, 10, 'l');
}

/* how many of item id we hold in any bag */
static u32 chr_held(u16 id)
{
	u32 n = 0;

	for (int b = 0; b < XI_BAGS; ++b)
		for (int i = 0; i < XI_BAG_SLOTS; ++i)
			if (g_zone.bag[b][i].id == id)
				n += g_zone.bag[b][i].count;
	return n;
}

static int have_key_item(u16 id);

/*
 * Entry i of area k's guide: where we stand and what it needs of what we
 * hold, then its walkthrough page, or without one what is known of it
 */
static void chr_guide(int k, int i)
{
	const struct chr_area *a = chr_area(g_chr_kind, k);
	const struct chr_entry *e = chr_entry(a, i);
	char line[512], where[160];
	u32 bytes = 0;
	char *page = chr_page(CHR_PAGES, a, e, &bytes);
	struct prog_step steps[CHR_STEPS_MOST];
	struct prog_sum sum;
	int nsteps, pl = 0;

	g_chr_area = k;
	g_chr_nlines = g_chr_top = g_chr_nlinks = g_chr_nmaps = 0;
	g_chr_used = 0;
	g_chr_here.kind = (u8)g_chr_kind;
	g_chr_here.which = (u8)k;
	g_chr_here.id = e->id;
	free(g_chr_buf);
	g_chr_size = bytes + bytes / 2 + 8192;
	g_chr_buf = malloc(g_chr_size);
	if (!g_chr_buf) {
		free(page);
		return;
	}
	snprintf(g_log_title, sizeof(g_log_title), "%s", chr_text(e->name));
	nsteps = prog_steps(&g_zone, a, e, steps, CHR_STEPS_MOST, &sum);
	snprintf(line, sizeof(line), "%s%s%s", chr_text(e->code),
		 *chr_text(e->code) ? "  " : "",
		 g_chr_said[chr_status(&g_zone, a, e)]);
	if (sum.total)
		snprintf(line + strlen(line), sizeof(line) - strlen(line),
			 "  %d/%d steps", sum.done, sum.total);
	chr_add(line, 0, 0, 'g');
	chr_kept_load();
	snprintf(line, sizeof(line), "%s  %s",
		 chr_find_to(g_chr_pin, g_chr_npins, g_chr_kind, k, e->id) >=
				 0 ?
			 "SELECT: unpin" :
			 "SELECT: pin to the top screen",
		 chr_hidden(g_chr_kind, k, e->id) ? "START: unhide" :
						    "START: hide");
	chr_add(line, 0, 0, 'd');
	if (nsteps)
		chr_add("RIGHT: tick the next step done  LEFT: take back", 0, 0,
			'd');
	for (int r = 0; r < e->nreqs; ++r) {
		const struct chr_req *q = chr_req(e, r);
		int have;

		if (!q)
			break;
		have = q->key_item ? have_key_item(q->id) :
				     chr_held(q->id) >= q->count;
		if (q->key_item)
			snprintf(line, sizeof(line), "Needs: %s (key item%s)",
				 name_in(&g_key_item_names, q->id),
				 have ? ", held" : "");
		else
			snprintf(line, sizeof(line),
				 "Needs: %u x %s (%lu held)", q->count,
				 item_name(q->id),
				 (unsigned long)chr_held(q->id));
		chr_add(line, 0, 10, have ? 'z' : 'd');
	}
	if (page) {
		for (const char *p = page; *p; ++pl) {
			size_t n = strcspn(p, "\n");

			if (pl < CHR_PAGE_LINES)
				g_chr_page_line[pl] = (u16)g_chr_nlines;
			chr_page_line(p, (u32)n);
			p += n + (p[n] == '\n');
		}
		free(page);
		/* each step's mark on the first line of its bullet */
		for (int t = 0; t < nsteps; ++t) {
			int at = steps[t].line;

			if (!steps[t].shown || at < 0 || at >= pl ||
			    at >= CHR_PAGE_LINES ||
			    g_chr_page_line[at] >= g_chr_nlines)
				continue;
			g_chr_line[g_chr_page_line[at]].mark = steps[t].shown;
		}
		return;
	}
	snprintf(where, sizeof(where), "%s%s%s%s%s%s", chr_text(e->npc),
		 *chr_text(e->npc) && *chr_text(e->zone) ? " - " : "",
		 chr_text(e->zone), *chr_text(e->place) ? " (" : "",
		 chr_text(e->place), *chr_text(e->place) ? ")" : "");
	chr_field("Start", where);
	chr_add(chr_text(e->desc), 0, 0, 't');
	chr_field("Reward", chr_text(e->reward));
	chr_field("Fame", chr_text(e->fame));
	chr_field("Title", chr_text(e->title));
	chr_field("Before", chr_text(e->before));
	chr_field("After", chr_text(e->after));
	for (int t = 0; t < e->nsteps; ++t) {
		snprintf(line, sizeof(line), "%d. %s", t + 1, chr_step(e, t));
		chr_add(line, 6, 6 + ui_print_width("1. "), 't');
	}
}

/* one of the guide's lines at y, run by run of a colour */
static void chr_draw_line(const struct chr_line *l, float y)
{
	const char *s = g_chr_buf + l->at;
	float x = LIST_X + 10 + l->x;
	char run[128], c = l->colour;
	int n = 0;

	if (l->rule) {
		ui_fill(LIST_X + 10, y + 8, LIST_X + LIST_W - 20, y + 9,
			0x8A7C4F96u);
		return;
	}
	/* a step: done green, the next a gold arrow, still to do grey */
	if (l->mark == STEP_DONE) {
		ui_fill(LIST_X + 3, y + 5, LIST_X + 9, y + 11, 0x8CE296FFu);
	} else if (l->mark == STEP_NEXT) {
		for (int i = 0; i < 4; ++i)
			ui_fill(LIST_X + 3 + i, y + 4 + i, LIST_X + 4 + i,
				y + 12 - i, UI_GOLD);
	} else if (l->mark == STEP_TODO) {
		ui_fill(LIST_X + 3, y + 5, LIST_X + 9, y + 11, 0x96A0B2FFu);
		ui_fill(LIST_X + 4, y + 6, LIST_X + 8, y + 10, 0x18203CFFu);
	}
	for (u32 i = 0; i <= l->len; ++i) {
		int code = i < l->len && s[i] == ESC;

		if ((i == l->len || code || n == (int)sizeof(run) - 1) && n) {
			run[n] = 0;
			ui_print(x, y, run, chr_colour(c));
			x += ui_print_width(run);
			n = 0;
		}
		if (i == l->len)
			break;
		if (code && i + 5 < l->len && s[i + 1] == 'I') {
			char hex[5] = { s[i + 2], s[i + 3], s[i + 4], s[i + 5],
					0 };

			item_icon((u16)strtoul(hex, NULL, 16), x, y);
			x += CHR_ICON_W;
			i += 5;
			continue;
		}
		if (code) {
			if (i + 1 < l->len)
				c = s[++i];
			continue;
		}
		run[n++] = s[i];
	}
}

/*
 * Records of Eminence (tools/chronicle3ds.py's chronicle_roe.bin, from
 * Chronicle's roe/): the menu's categories, their sub-categories and
 * objectives, and each record by id. Where we stand with one is the
 * server's (xinet's roe_*): done (0x112), set and its count (0x111), or
 * hidden by a gate: a record to have done, a byte of 0x110, our Unity.
 * A on an objective's page sets it (0x10C), Y takes it off (0x10D).
 */
#define ROE_PATH DATA_FILE("chronicle_roe.bin")
#define ROE_RECORDS 4096
#define ROE_RECORD 40
#define ROE_NODE 16
#define ROE_CURRENT 32 /* the game's list: 63, 42, then 0 to 29 */
enum { ROE_NOT, ROE_SET, ROE_DONE, ROE_AGAIN, ROE_LOCKED };
static const char *const g_roe_said[] = { "", "Set", "Done", "Set again",
					  "Locked" };
static u8 *g_roe;
static size_t g_roe_size;
static u16 g_roe_ncats, g_roe_nsubs;
static u32 g_roe_nlisted, g_roe_ngates;
static int g_roe_cat, g_roe_sub, g_roe_id = -1; /* the guide's, or -1 */
static u16 g_roe_current[ROE_CURRENT];
static int g_roe_ncurrent;
static u32 g_roe_shown; /* xinet's roe_changes the page shows */

static int roe_ready(void)
{
	if (g_roe)
		return 1;
	g_roe = read_all(ROE_PATH, &g_roe_size, 0);
	if (!g_roe || g_roe_size < 20 || memcmp(g_roe, "XC3R0001", 8)) {
		free(g_roe);
		g_roe = NULL;
		return 0;
	}
	memcpy(&g_roe_ncats, g_roe + 8, 2);
	memcpy(&g_roe_nsubs, g_roe + 10, 2);
	memcpy(&g_roe_nlisted, g_roe + 12, 4);
	memcpy(&g_roe_ngates, g_roe + 16, 4);
	return 1;
}

static const u8 *roe_cat(int k)
{
	return g_roe + 20 + (size_t)ROE_NODE * k;
}

static const u8 *roe_sub(int k)
{
	return roe_cat(g_roe_ncats) + (size_t)ROE_NODE * k;
}

static u16 roe_listed(u32 k)
{
	u16 id;

	memcpy(&id, roe_sub(g_roe_nsubs) + 2 * k, 2);
	return id;
}

static u32 roe_gate(u32 k)
{
	u32 g;

	memcpy(&g, roe_sub(g_roe_nsubs) + 2 * g_roe_nlisted + 4 * k, 4);
	return g;
}

static const u8 *roe_record(int id)
{
	return roe_sub(g_roe_nsubs) + 2 * g_roe_nlisted + 4 * g_roe_ngates +
	       (size_t)ROE_RECORD * id;
}

static u32 roe_word(const u8 *p, int at)
{
	u32 v;

	memcpy(&v, p + at, 4);
	return v;
}

static const char *roe_text(u32 at)
{
	const u8 *base = roe_record(ROE_RECORDS);

	return base + at < g_roe + g_roe_size ? (const char *)base + at : "";
}

/* a record's name, for the server's messages about it */
static const char *roe_name(u32 id)
{
	if (id >= ROE_RECORDS || !roe_ready())
		return "an objective";
	return roe_text(roe_word(roe_record((int)id), 0));
}

static int roe_is_done(int id)
{
	return id >= 0 && id < ROE_RECORDS &&
	       g_zone.roe_done[id >> 3] >> (id & 7) & 1;
}

/* its slot among those set, or -1 */
static int roe_slot(int id)
{
	for (int i = 0; i < 64; ++i)
		if ((int)(g_zone.roe_slot[i] & 0xFFF) == id && id)
			return i;
	return -1;
}

/* whether gates n from at all pass, as the client ANDs them */
static int roe_gates_pass(u32 at, int n)
{
	for (int i = 0; i < n; ++i) {
		u32 g = roe_gate(at + i), kind = g >> 16, v = g & 0xFFFF;

		if ((kind == 1 && g_zone.roe_quarters == 15 &&
		     !roe_is_done((int)v)) ||
		    (kind == 6 &&
		     g_zone.roe_gate[(v >> 8) & 7] != (v & 0xFF)) ||
		    (kind == 7 && g_zone.unity && g_zone.unity != v))
			return 0;
	}
	return 1;
}

static int roe_status(int id, const u8 *sub, const u8 *cat)
{
	const u8 *r = roe_record(id);
	int slot = roe_slot(id), done = roe_is_done(id);

	if (done && slot >= 0)
		return ROE_AGAIN;
	if (done)
		return ROE_DONE;
	if (slot >= 0)
		return ROE_SET;
	if (!roe_gates_pass(roe_word(r, 28), r[32]) ||
	    (sub && !roe_gates_pass(roe_word(sub, 8), sub[12])) ||
	    (cat && !roe_gates_pass(roe_word(cat, 8), cat[12])))
		return ROE_LOCKED;
	return ROE_NOT;
}

/* a sub-category's objectives done, of those not locked */
static void roe_count_sub(const u8 *sub, const u8 *cat, int *done, int *total)
{
	u16 first, n;

	memcpy(&first, sub + 4, 2);
	memcpy(&n, sub + 6, 2);
	for (u32 k = first; k < (u32)first + n && k < g_roe_nlisted; ++k) {
		int st = roe_status(roe_listed(k), sub, cat);

		*total += st != ROE_LOCKED;
		*done += st == ROE_DONE || st == ROE_AGAIN;
	}
}

static void roe_count_cat(int c, int *done, int *total)
{
	const u8 *cat = roe_cat(c);
	u16 first, n;

	memcpy(&first, cat + 4, 2);
	memcpy(&n, cat + 6, 2);
	for (int k = first; k < first + n && k < g_roe_nsubs; ++k)
		roe_count_sub(roe_sub(k), cat, done, total);
}

/* the objectives set, in the game's order */
static void roe_find_current(void)
{
	static const int head[] = { 63, 42 };

	g_roe_ncurrent = 0;
	for (int i = -2; i < 30; ++i) {
		int id =
			(int)(g_zone.roe_slot[i < 0 ? head[i + 2] : i] & 0xFFF);

		if (id)
			g_roe_current[g_roe_ncurrent++] = (u16)id;
	}
}

/* a set record whose count has reached its goal: its reward to claim */
static int roe_claimable(int id)
{
	int slot = roe_slot(id);
	u32 goal = roe_word(roe_record(id), 8);

	return slot >= 0 && goal && (g_zone.roe_slot[slot] >> 12) >= goal;
}

static void roe_name_row(int id, struct row *r)
{
	int slot = roe_slot(id), st = roe_status(id, NULL, NULL);
	u32 goal = roe_word(roe_record(id), 8);

	snprintf(r->left, sizeof(r->left), "%s",
		 roe_text(roe_word(roe_record(id), 0)));
	if (st == ROE_SET || st == ROE_AGAIN)
		snprintf(r->right, sizeof(r->right), "%lu/%lu",
			 (unsigned long)(g_zone.roe_slot[slot] >> 12),
			 (unsigned long)goal);
	else
		snprintf(r->right, sizeof(r->right), "%s", g_roe_said[st]);
	r->colour = st == ROE_SET || st == ROE_AGAIN ? CHR_NOW_COLOUR :
		    st == ROE_DONE		     ? UI_GREY :
		    st == ROE_LOCKED		     ? 0x707888FFu :
						       UI_WHITE;
}

static int roe_home_rows(void)
{
	return g_roe_ncats + 1 + g_roe_ncurrent;
}

static void roe_home_row(int k, struct row *r)
{
	int done = 0, total = 0;

	if (k < g_roe_ncats) {
		roe_count_cat(k, &done, &total);
		snprintf(r->left, sizeof(r->left), "%s",
			 roe_text(roe_word(roe_cat(k), 0)));
		r->crest = chr_crest(0, 32);
		snprintf(r->right, sizeof(r->right), "%d/%d  %d%%", done, total,
			 percent(done, total));
		r->bar = (u8)(1 + percent(done, total));
	} else if (k == g_roe_ncats) {
		snprintf(r->left, sizeof(r->left), "Current");
		snprintf(r->right, sizeof(r->right), "%d/30", g_roe_ncurrent);
		r->colour = UI_GREY;
	} else {
		roe_name_row(g_roe_current[k - g_roe_ncats - 1], r);
	}
}

static int roe_sub_rows(void)
{
	u16 n;

	memcpy(&n, roe_cat(g_roe_cat) + 6, 2);
	return n;
}

static void roe_sub_row(int k, struct row *r)
{
	u16 first;
	int done = 0, total = 0;
	const u8 *sub;

	memcpy(&first, roe_cat(g_roe_cat) + 4, 2);
	sub = roe_sub(first + k);
	roe_count_sub(sub, roe_cat(g_roe_cat), &done, &total);
	snprintf(r->left, sizeof(r->left), "%s", roe_text(roe_word(sub, 0)));
	snprintf(r->right, sizeof(r->right), "%d/%d", done, total);
	r->bar = (u8)(1 + percent(done, total));
}

static int roe_obj_rows(void)
{
	u16 n;

	memcpy(&n, roe_sub(g_roe_sub) + 6, 2);
	return n;
}

static int roe_obj_at(int k)
{
	u16 first;

	memcpy(&first, roe_sub(g_roe_sub) + 4, 2);
	return roe_listed(first + k);
}

static void roe_obj_row(int k, struct row *r)
{
	roe_name_row(roe_obj_at(k), r);
}

/* record id's page, in the guide's lines */
static void roe_guide(int id)
{
	const u8 *r = roe_record(id);
	int slot = roe_slot(id), st = roe_status(id, NULL, NULL);
	char line[512];

	g_roe_id = id;
	g_roe_shown = g_zone.roe_changes;
	g_chr_nlines = g_chr_top = g_chr_nlinks = g_chr_nmaps = 0;
	g_chr_used = 0;
	free(g_chr_buf);
	g_chr_size = 8192;
	g_chr_buf = malloc(g_chr_size);
	if (!g_chr_buf)
		return;
	snprintf(g_log_title, sizeof(g_log_title), "%s",
		 roe_text(roe_word(r, 0)));
	if (slot >= 0)
		snprintf(line, sizeof(line), "%s  %lu/%lu", g_roe_said[st],
			 (unsigned long)(g_zone.roe_slot[slot] >> 12),
			 (unsigned long)roe_word(r, 8));
	else
		snprintf(line, sizeof(line), "%s%sGoal %lu%s", g_roe_said[st],
			 *g_roe_said[st] ? "  " : "",
			 (unsigned long)roe_word(r, 8),
			 r[33] ? "  (repeatable)" : "");
	chr_add(line, 0, 0, 'g');
	chr_add(roe_text(roe_word(r, 4)), 0, 0, 't');
	snprintf(
		line, sizeof(line),
		"\x1blRewards: \x1bt%lu sparks, %lu EXP, %lu CP, %lu accolades",
		(unsigned long)roe_word(r, 12), (unsigned long)roe_word(r, 16),
		(unsigned long)roe_word(r, 20), (unsigned long)roe_word(r, 24));
	chr_add(line, 0, 10, 'l');
	if (r[34] != 0xFF) {
		const struct chr_area *a = chr_area(r[34], r[35]);
		u16 lid;

		memcpy(&lid, r + 36, 2);
		for (int i = 0; a && i < a->n; ++i)
			if (chr_entry(a, i)->id == lid) {
				g_chr_link[0].kind = r[34];
				g_chr_link[0].which = r[35];
				g_chr_link[0].id = lid;
				g_chr_nlinks = 1;
				snprintf(line, sizeof(line),
					 "\x1blPart of: \x1bq%s",
					 chr_text(chr_entry(a, i)->name));
				chr_add(line, 0, 10, 'l');
			}
	}
	chr_add(st == ROE_LOCKED ?
			"Not offered yet: another record or a choice opens it." :
		roe_claimable(id)	 ? "A: claim its reward" :
		slot >= 0		 ? "Y: take it off your objectives" :
		st == ROE_DONE && !r[33] ? "Done, and not to be done again." :
					   "A: set it as an objective",
		0, 0, 'd');
}

static int chr_page_rows(void);
static int chr_go(struct chr_to to);
static int chr_open_link(int k);
static void chr_open_map(int k);
static int zone_named(const char *name);

/* the name of the entry the guide's link k is to */
static const char *chr_link_name(int k)
{
	const struct chr_area *a =
		chr_area(g_chr_link[k].kind, g_chr_link[k].which);

	for (int e = 0; a && e < a->n; ++e)
		if (chr_entry(a, e)->id == g_chr_link[k].id)
			return chr_text(chr_entry(a, e)->name);
	return "";
}

/*
 * A tap on a guide's line: a quest's or mission's name (violet) opens its
 * guide, a zone's (green) its map, as the Links page would
 */
static int chr_guide_tap(int px, int py)
{
	int at = g_chr_top + (py - (LIST_Y + 6)) / CHR_LINE_H;
	const struct chr_line *l;
	const char *s;
	float x;
	char c, word[64];
	u32 i = 0;

	if (py < LIST_Y + 6 || at >= g_chr_nlines || g_roe_id >= 0)
		return 0;
	l = &g_chr_line[at];
	s = g_chr_buf + l->at;
	x = LIST_X + 10 + l->x;
	c = l->colour;
	while (i < l->len) {
		u32 start = i;
		int n = 0;
		float w = 0.0f;

		if (s[i] == ESC && i + 5 < l->len && s[i + 1] == 'I') {
			x += CHR_ICON_W;
			i += 6;
			continue;
		}
		if (s[i] == ESC && i + 1 < l->len) {
			c = s[i + 1];
			i += 2;
			continue;
		}
		for (; i < l->len && s[i] != ESC; ++i)
			if (n + 1 < (int)sizeof(word))
				word[n++] = s[i];
		word[n] = 0;
		w = ui_print_width(word);
		if (px >= x && px < x + w && (c == 'q' || c == 'z')) {
			char want[64], have[64];

			folded(word, want, sizeof(want));
			for (int k = 0; c == 'q' && k < g_chr_nlinks; ++k) {
				folded(chr_link_name(k), have, sizeof(have));
				if (!strcmp(want, have) ||
				    (want[0] && strstr(have, want) == have))
					return chr_open_link(k);
			}
			for (int k = 0; c == 'z' && k < g_chr_nmaps; ++k) {
				folded(g_chr_map[k].zone, have, sizeof(have));
				if (!strcmp(want, have)) {
					chr_open_map(k);
					return 1;
				}
			}
			return 0;
		}
		x += w;
		(void)start;
	}
	return 0;
}

static void page_chr_guide(void)
{
	float y = LIST_Y + 6, bar_h = PAGE_ROWS * ROW_H - 4;

	backdrop(g_log_title, "");
	ui_frame(LIST_X, LIST_Y, LIST_W, PAGE_ROWS * ROW_H + 8, 1.0f, 1);
	for (int i = g_chr_top; i < g_chr_nlines && i < g_chr_top + CHR_SEEN;
	     ++i, y += CHR_LINE_H)
		chr_draw_line(&g_chr_line[i], y);
	if (g_chr_nlines > CHR_SEEN) {
		float x = LIST_X + LIST_W - 11, top = LIST_Y + 6;

		ui_fill(x, top, x + 4, top + bar_h, 0x00000060u);
		ui_fill(x, top + bar_h * g_chr_top / g_chr_nlines, x + 4,
			top + bar_h * (g_chr_top + CHR_SEEN) / g_chr_nlines,
			UI_GOLD);
	}
	ui_print(12, 218,
		 g_roe_id >= 0 ? "A: set  Y: take off  B: back" :
		 g_chr_nlinks + g_chr_nmaps ?
				 "D-pad, L/R: scroll  Y: links  B: back" :
				 "D-pad: scroll  L/R: page  B: back",
		 UI_GREY);
	ui_show(1);
}

static void page_chr(void)
{
	char corner[64], title[64];
	int done = 0, total = 0;

	if (g_main == MAIN_CHR_GUIDE) {
		page_chr_guide();
		return;
	}
	if (g_main == MAIN_CHR_LINKS) {
		page_list(g_log_title, "Links", g_chr_nlinks + g_chr_nmaps,
			  g_main_at, g_main_top, chr_link_row, "None",
			  "A: open  B: back");
		return;
	}
	if (g_main == MAIN_CHR_HOME && g_chr_kind == CHR_KINDS) {
		roe_find_current();
		for (int k = 0; k < g_roe_ncats; ++k)
			roe_count_cat(k, &done, &total);
		snprintf(corner, sizeof(corner), "%d/%d  %d%%", done, total,
			 percent(done, total));
		page_list("Records", corner, roe_home_rows(), g_main_at,
			  g_main_top, roe_home_row, "",
			  "A: open  Y: Missions  B: back");
		return;
	}
	if (g_main == MAIN_ROE_SUBS || g_main == MAIN_ROE_OBJS) {
		const u8 *node = g_main == MAIN_ROE_SUBS ? roe_cat(g_roe_cat) :
							   roe_sub(g_roe_sub);

		snprintf(title, sizeof(title), "%s",
			 roe_text(roe_word(node, 0)));
		page_list(title, "", chr_page_rows(), g_main_at, g_main_top,
			  g_main == MAIN_ROE_SUBS ? roe_sub_row : roe_obj_row,
			  "None", "A: open  B: back");
		return;
	}
	if (g_main == MAIN_CHR_HOME) {
		for (int k = 0; k < chr_areas(g_chr_kind); ++k) {
			int d, now, t;

			chr_count(&g_zone, chr_area(g_chr_kind, k), &d, &now,
				  &t);
			done += d;
			total += t;
		}
		snprintf(corner, sizeof(corner), "%d/%d  %d%%", done, total,
			 percent(done, total));
		page_list(g_chr_kind == CHR_QUESTS ? "Quests" : "Missions",
			  corner, chr_home_rows(), g_main_at, g_main_top,
			  chr_home_row, "",
			  g_chr_kind == CHR_QUESTS ?
				  "A: open  Y: Records  B: back" :
				  "A: open  Y: Quests  B: back");
		return;
	}
	chr_count(&g_zone, chr_area(g_chr_kind, g_chr_area), &done, &(int){ 0 },
		  &total);
	snprintf(title, sizeof(title), "%s",
		 chr_text(chr_area(g_chr_kind, g_chr_area)->name));
	snprintf(corner, sizeof(corner), "%d%%  %s", percent(done, total),
		 g_chr_query[0] ? g_chr_query : g_chr_filter[g_chr_show]);
	page_list(title, corner, g_chr_nrows, g_main_at, g_main_top,
		  chr_area_row, "None", "A: guide  Y: show  SELECT: find");
	if (g_chr_searching) {
		ui_fill(6, 96, UI_W - 6, 214, 0x101828F0u);
		ui_print(12, 98, "Find:", UI_GOLD);
		ui_print(60, 98, kb_text(), UI_WHITE);
		kb_draw(8, 116, UI_W - 16, 96);
		ui_show(1);
	}
}

/*
 * The pinned entries' names on the top screen, at its top left (the
 * status icons are at its right). Their next steps are on the Main tab.
 */
#define PIN_X 2.0f
#define PIN_TEXT_W 236.0f

/* how much of s fits on one line w wide, broken at a space if it can */
static size_t small_break(const char *s, float w)
{
	char t[256];
	size_t n = strlen(s), fit = 0, space = 0;

	if (ui_small_width(s) <= w)
		return n;
	for (size_t k = 1; k <= n && k < sizeof(t); ++k) {
		snprintf(t, sizeof(t), "%.*s", (int)k, s);
		if (ui_small_width(t) > w)
			break;
		fit = k;
		if (s[k] == ' ')
			space = k;
	}
	return space ? space : fit;
}

/*
 * The Wayfinder (way.h): the first pin's step's place and the route to
 * it, made again when the step or our zone changes, and every
 * WAY_EVERY_MS as we move. The map draws its legs in our zone.
 */
#define WAY_EVERY_MS 2000
#define WAY_THERE 5.0f /* this near a found place, we are there */
#define EFFECT_MOUNTED 252
static void config_save(void);

static int riding(void)
{
	for (int i = 0; i < XI_EFFECTS; ++i)
		if (g_zone.effects[i] == EFFECT_MOUNTED)
			return 1;
	return 0;
}

static void way_update(const struct chr_area *a, const struct chr_entry *e,
		       const char *step)
{
	static u64 at;
	static u32 was_step;
	static u16 was_zone;
	static int was_mode = -1;
	u32 key = way_to_found() ?
			  0x80000000u | (u32)way_found() :
			  (u32)(uintptr_t)step ^ (u32)e->id << 16 ^ a->which;

	way_known_load(g_login.character);
	if (key == was_step && g_zone.zone == was_zone &&
	    way_mode() == was_mode && osGetTime() - at < WAY_EVERY_MS)
		return;
	was_step = key;
	was_zone = g_zone.zone;
	was_mode = way_mode();
	at = osGetTime();
	g_nway = 0;
	way_rider(g_zone.stats.level, riding());
	if (way_to_found()) {
		way_place_target(way_found(), &g_way_to);
		/* there: the pinned step is where we go again */
		if (g_way_to.zone == g_zone.zone &&
		    (g_way_to.found == WAY_ZONE ||
		     hypotf(g_way_to.x - g_me[0], g_way_to.z - g_me[2]) <
			     WAY_THERE)) {
			char line[96];

			snprintf(line, sizeof(line), "Arrived: %s.",
				 g_way_to.name);
			say_long(line);
			way_set_found(-1);
			g_tab_dirty = 1;
			config_save();
			return;
		}
		g_nway = way_route(g_zone.zone, g_me[0], g_me[2], &g_way_to,
				   g_zone.bag[0][0].count, g_way, WAY_LEGS);
	} else if (a && way_target(a->kind, a->which, e->id, step, &g_way_to)) {
		g_nway = way_route(g_zone.zone, g_me[0], g_me[2], &g_way_to,
				   g_zone.bag[0][0].count, g_way, WAY_LEGS);
	}
	/* the first leg on foot, along the ground (waygrid.h) */
	if (g_nway && g_way[0].how == WAY_WALK)
		waygrid_ask(g_zone.zone, g_me, g_way[0].to_x, g_way[0].to_z);
}

/* the compass point from us to x, z: north is +z */
static const char *way_point(float x, float z)
{
	static const char *const point[8] = { "N", "NE", "E", "SE",
					      "S", "SW", "W", "NW" };
	float a = atan2f(x - g_me[0], z - g_me[2]) * 180.0f / (float)M_PI;

	return point[(int)floorf((a + 360.0f + 22.5f) / 45.0f) % 8];
}

/* where the Way line points (its next turn), for the compass; ok 1 */
static float g_way_head[2];
static int g_way_head_ok;

/* the first leg to take, as the pin says it: "" with no route */
static void way_line(char *out, size_t size)
{
	static float ground[WAYGRID_POINTS][2];
	const struct way_leg *l = &g_way[0],
			     *next = g_nway > 1 ? &g_way[1] : NULL;
	float asked[2], at[2] = { g_me[0], g_me[2] }, far = 0.0f;
	float head[2] = { l->to_x, l->to_z };
	int n = waygrid_path(ground, asked);
	char where[64];

	out[0] = 0;
	g_way_head_ok = 0;
	if (!g_nway)
		return;
	if (l->how == WAY_SPELL) {
		snprintf(out, size, "Way: cast %s, to %s",
			 name_in(&g_spell_names, (u16)l->to),
			 map_zone_name(l->to_zone));
		return;
	}
	if (l->how == WAY_MOUNT) {
		snprintf(out, size, "Way: call your mount");
		return;
	}
	if (l->how == WAY_RENT) {
		snprintf(out, size, "Way: rent a chocobo here, %lu gil",
			 (unsigned long)l->gil);
		return;
	}
	/*
	 * how far along the ground path when there is one for this leg, and
	 * the way to its next turn; else straight to the leg's end
	 */
	if (n < 2 || asked[0] != l->to_x || asked[1] != l->to_z)
		n = 0;
	for (int i = 1; i < n - 1; ++i) {
		far += hypotf(ground[i][0] - at[0], ground[i][1] - at[1]);
		at[0] = ground[i][0];
		at[1] = ground[i][1];
	}
	far += hypotf(l->to_x - at[0], l->to_z - at[1]);
	if (n > 2) {
		head[0] = ground[1][0];
		head[1] = ground[1][1];
	}
	if (next && next->how == WAY_LINE)
		snprintf(where, sizeof(where), "to %s",
			 map_zone_name(next->to_zone));
	else if (next && next->how == WAY_HOME_POINT)
		snprintf(where, sizeof(where), "crystal, to %s",
			 hp_name(next->to));
	else if (next && next->how == WAY_GUIDE)
		snprintf(where, sizeof(where), "guide, to %s",
			 map_zone_name(next->to_zone));
	else if (next && next->how == WAY_WAYPOINT)
		snprintf(where, sizeof(where), "waypoint, to %s",
			 map_zone_name(next->to_zone));
	else if (next && next->how == WAY_RIDE)
		snprintf(where, sizeof(where), "%s to %s",
			 next->to == 0xFFFF ? "ferry" : "airship",
			 map_zone_name(next->to_zone));
	else if (next && next->how == WAY_RENT)
		snprintf(where, sizeof(where), "chocobo stable, %lu gil",
			 (unsigned long)next->gil);
	else if (g_way_to.found == WAY_ZONE)
		snprintf(where, sizeof(where), "%s",
			 map_zone_name(g_way_to.zone));
	else
		snprintf(where, sizeof(where), "%s", g_way_to.name);
	snprintf(out, size, "%s: %s, %.0f' %s", l->riding ? "Ride" : "Way",
		 where, far, way_point(head[0], head[1]));
	g_way_head[0] = head[0];
	g_way_head[1] = head[1];
	g_way_head_ok = l->zone == g_zone.zone;
}

/*
 * The pins' next steps and the way to the first, on the Main tab under
 * its row of L3, Pin, Guide and R3 (show_tab_page). The top screen keeps
 * the pins' names. The way's distance changes as we walk, so the page is
 * made again for new lines at most every PIN_ROWS_EVERY_MS.
 */
#define PIN_ROWS 6
#define PIN_ROW_H 13
/* the lines' window, its frame's width and the text's room inside */
#define PIN_FRAME_X 8
#define PIN_FRAME_IN 6
#define PIN_ROWS_W (UI_W - 2 * (PIN_FRAME_X + PIN_FRAME_IN))
#define PIN_ROWS_EVERY_MS 250
#define PIN_CHARS 256
#define WAY_COLOUR_TEXT 0x88D8FFFFu
/* a row's colour that marks it the To: row: the found place's name */
#define PIN_TO_ROW 0u
static char g_pin_row[PIN_ROWS][PIN_CHARS];
/* where the To: row was drawn on the Main tab, -1 when it was not */
static float g_pin_to_y = -1.0f;

/* the To: row touched: its x clears the found place, else it switches */
static int pin_to_touch(int px, int py)
{
	if (g_pin_to_y < 0.0f || py < g_pin_to_y ||
	    py >= g_pin_to_y + PIN_ROW_H)
		return 0;
	if (px >= UI_W - PIN_FRAME_X - PIN_FRAME_IN - 20)
		way_set_found(-1);
	else
		way_toggle_found();
	g_tab_dirty = 1;
	config_save();
	return 1;
}
static u32 g_pin_colour[PIN_ROWS];
static int g_npin_rows;

static void pin_row(char rows[][PIN_CHARS], u32 *colour, int *n,
		    const char *text, u32 c)
{
	if (*n >= PIN_ROWS)
		return;
	snprintf(rows[*n], sizeof(rows[0]), "%s", text);
	colour[(*n)++] = c;
}

static void pin_rows_set(char rows[][PIN_CHARS], const u32 *colour, int n)
{
	static u64 at;
	int same = n == g_npin_rows;

	for (int r = 0; same && r < n; ++r)
		same = colour[r] == g_pin_colour[r] &&
		       !strcmp(rows[r], g_pin_row[r]);
	if (same || (n == g_npin_rows && osGetTime() - at < PIN_ROWS_EVERY_MS))
		return;
	at = osGetTime();
	memcpy(g_pin_row, rows, sizeof(g_pin_row[0]) * n);
	memcpy(g_pin_colour, colour, sizeof(g_pin_colour[0]) * n);
	g_npin_rows = n;
	g_tab_dirty = 1;
}

/* where the pins' names end at the top left, 4 with none */
static float g_pins_end = 4.0f;

static void chr_pins_draw(void)
{
	char rows[PIN_ROWS][PIN_CHARS], way[96];
	u32 colour[PIN_ROWS];
	const struct chr_area *way_a = NULL;
	const struct chr_entry *way_e = NULL;
	const char *way_step = NULL;
	float y = 4.0f;
	int nrows = 0;
	int pins = !g_chr_pins_off && g_chr_npins;
	struct way_place found;

	chr_kept_load();
	if (way_found() >= 0) {
		way_ready();
		if (way_place(way_found(), &found))
			pin_row(rows, colour, &nrows, found.name, PIN_TO_ROW);
	}
	if (pins && !chr_ready())
		pins = 0;
	for (int p = 0; pins && p < g_chr_npins; ++p) {
		const struct chr_area *a =
			chr_area(g_chr_pin[p].kind, g_chr_pin[p].which);
		char name[64], next[256], first[256], *rest;
		const char *step = NULL;
		size_t cut;

		for (int i = 0; a && i < a->n; ++i) {
			const struct chr_entry *e = chr_entry(a, i);

			if (e->id != g_chr_pin[p].id)
				continue;
			struct prog_sum sum;

			snprintf(name, sizeof(name), "%s", chr_text(e->name));
			if (prog_steps(&g_zone, a, e, NULL, 0, &sum) &&
			    sum.total) {
				snprintf(name + strlen(name),
					 sizeof(name) - strlen(name), "  %d/%d",
					 sum.done, sum.total);
				step = sum.next;
				snprintf(next, sizeof(next), "Next: %s %s",
					 sum.next ? chr_short(sum.next) : "-",
					 sum.count);
			} else {
				step = e->nsteps ? chr_step(e, 0) : NULL;
				snprintf(next, sizeof(next), "Next: %s",
					 step ? chr_short(step) : "-");
			}
			/* the first pin's step: the way to its place */
			if (!step && e->nsteps)
				step = chr_step(e, 0);
			if (!p && step) {
				way_a = a;
				way_e = e;
				way_step = step;
			}
			/* the name here, the next step below on two lines */
			cut = small_break(next, PIN_ROWS_W);
			rest = next + cut;
			snprintf(first, sizeof(first), "%.*s", (int)cut, next);
			while (*rest == ' ')
				++rest;
			fit_small(name, sizeof(name), PIN_TEXT_W);
			fit_small(rest, sizeof(next) - (size_t)(rest - next),
				  PIN_ROWS_W);
			ui_fill(PIN_X, y - 1, PIN_X + 4 + ui_small_width(name),
				y + 14, 0x00000070u);
			ui_print_small(PIN_X + 2, y, name, UI_GOLD);
			y += 17.0f;
			pin_row(rows, colour, &nrows, first, UI_WHITE);
			if (*rest)
				pin_row(rows, colour, &nrows, rest, UI_WHITE);
			break;
		}
	}
	/* the way: to the found place when chosen, else the first step */
	way[0] = 0;
	if (way_to_found() || way_step) {
		way_update(way_a, way_e, way_step);
		way_line(way, sizeof(way));
		fit_small(way, sizeof(way), PIN_ROWS_W);
	} else {
		g_nway = 0;
		g_way_head_ok = 0;
	}
	if (way[0])
		pin_row(rows, colour, &nrows, way, WAY_COLOUR_TEXT);
	pin_rows_set(rows, colour, nrows);
	g_pins_end = y;
}

static int chr_page_rows(void)
{
	if (g_chr_kind == CHR_KINDS && g_main == MAIN_CHR_HOME)
		return roe_home_rows();
	if (g_main == MAIN_ROE_SUBS)
		return roe_sub_rows();
	if (g_main == MAIN_ROE_OBJS)
		return roe_obj_rows();
	return g_main == MAIN_CHR_HOME	? chr_home_rows() :
	       g_main == MAIN_CHR_AREA	? g_chr_nrows :
	       g_main == MAIN_CHR_LINKS ? g_chr_nlinks + g_chr_nmaps :
					  0;
}

static void chr_open_guide(int k, int i, int back)
{
	g_chr_nhist = 0;
	chr_guide(k, i);
	g_chr_back = back;
	page_leave();
	page_enter(MAIN_CHR_GUIDE);
}

/* the guide's link k followed, B coming back: 1 when it opened */
static int chr_open_link(int k)
{
	if (g_chr_nhist == CHR_HISTORY)
		memmove(g_chr_hist, g_chr_hist + 1,
			sizeof(g_chr_hist) - sizeof(*g_chr_hist));
	if (g_chr_nhist < CHR_HISTORY)
		++g_chr_nhist;
	g_chr_hist[g_chr_nhist - 1] = g_chr_here;
	if (chr_go(g_chr_link[k]))
		return 1;
	--g_chr_nhist;
	return 0;
}

/* the guide of entry to, on the guide's page: 0 when there is none */
static int chr_go(struct chr_to to)
{
	const struct chr_area *a = chr_area(to.kind, to.which);

	for (int i = 0; a && i < a->n; ++i)
		if (chr_entry(a, i)->id == to.id) {
			g_chr_kind = to.kind;
			chr_guide(to.which, i);
			page_leave();
			page_enter(MAIN_CHR_GUIDE);
			return 1;
		}
	return 0;
}

/* the buttons on Chronicle's pages, after list_move */
static void chr_pad(u32 down)
{
	int n = chr_areas(g_chr_kind);

	if (g_main == MAIN_CHR_GUIDE && g_roe_id >= 0) {
		int most = g_chr_nlines > CHR_SEEN ? g_chr_nlines - CHR_SEEN :
						     0;

		g_chr_top += down & KEY_DDOWN ? 1 : down & KEY_DUP ? -1 : 0;
		g_chr_top = g_chr_top < 0    ? 0 :
			    g_chr_top > most ? most :
					       g_chr_top;
		if (down & KEY_A && roe_status(g_roe_id, NULL, NULL) == ROE_NOT)
			xi_zone_roe(&g_zone, (u16)g_roe_id, 1);
		else if (down & KEY_A && roe_claimable(g_roe_id))
			xi_zone_roe_claim(&g_zone, (u16)g_roe_id);
		else if (down & KEY_Y && roe_slot(g_roe_id) >= 0)
			xi_zone_roe(&g_zone, (u16)g_roe_id, 0);
		else if (down & KEY_B) {
			g_roe_id = -1;
			page_leave();
			page_enter(g_chr_back);
		}
		return;
	}
	if (g_main == MAIN_ROE_SUBS || g_main == MAIN_ROE_OBJS ||
	    (g_main == MAIN_CHR_HOME && g_chr_kind == CHR_KINDS)) {
		int at = g_main_at, back = g_main;

		if (down & KEY_B) {
			page_leave();
			page_enter(g_main == MAIN_ROE_OBJS ? MAIN_ROE_SUBS :
				   g_main == MAIN_ROE_SUBS ? MAIN_CHR_HOME :
							     MAIN_TOP);
		} else if (down & KEY_Y && g_main == MAIN_CHR_HOME) {
			g_chr_kind = CHR_MISSIONS;
			chr_find_now();
			g_main_at = g_main_top = 0;
		} else if (down & KEY_A && g_main == MAIN_CHR_HOME &&
			   at < g_roe_ncats) {
			g_roe_cat = at;
			page_leave();
			page_enter(MAIN_ROE_SUBS);
			g_main_at = g_main_top = 0;
		} else if (down & KEY_A && g_main == MAIN_ROE_SUBS) {
			u16 first;

			memcpy(&first, roe_cat(g_roe_cat) + 4, 2);
			g_roe_sub = first + at;
			page_leave();
			page_enter(MAIN_ROE_OBJS);
			g_main_at = g_main_top = 0;
		} else if (down & KEY_A &&
			   (g_main == MAIN_ROE_OBJS || at > g_roe_ncats)) {
			roe_guide(g_main == MAIN_ROE_OBJS ?
					  roe_obj_at(at) :
					  g_roe_current[at - g_roe_ncats - 1]);
			g_chr_back = back;
			page_leave();
			page_enter(MAIN_CHR_GUIDE);
		}
		return;
	}

	if (g_main == MAIN_CHR_LINKS) {
		if (down & KEY_A && g_main_at < g_chr_nlinks) {
			chr_open_link(g_main_at);
		} else if (down & KEY_A && g_main_at >= g_chr_nlinks &&
			   g_main_at < g_chr_nlinks + g_chr_nmaps) {
			chr_open_map(g_main_at - g_chr_nlinks);
		} else if (down & KEY_B) {
			page_leave();
			page_enter(MAIN_CHR_GUIDE);
		}
		return;
	}
	if (g_main == MAIN_CHR_GUIDE && down & KEY_Y &&
	    g_chr_nlinks + g_chr_nmaps) {
		page_leave();
		page_enter(MAIN_CHR_LINKS);
		g_main_at = g_main_top = 0;
		return;
	}
	if (g_main == MAIN_CHR_GUIDE &&
	    down & (KEY_SELECT | KEY_START | KEY_DRIGHT | KEY_DLEFT)) {
		const struct chr_area *a =
			chr_area(g_chr_here.kind, g_chr_here.which);

		for (int i = 0; a && i < a->n; ++i)
			if (chr_entry(a, i)->id == g_chr_here.id) {
				int top = g_chr_top;

				if (down & KEY_DRIGHT)
					prog_tick_next(&g_zone, a,
						       chr_entry(a, i));
				else if (down & KEY_DLEFT)
					prog_untick(a, chr_entry(a, i));
				else if (down & KEY_SELECT)
					chr_toggle(g_chr_pin, &g_chr_npins,
						   CHR_PINS, g_chr_here);
				else
					chr_toggle(g_chr_hide, &g_chr_nhides,
						   CHR_HIDES, g_chr_here);
				chr_guide(g_chr_here.which, i);
				g_chr_top = top;
				break;
			}
		return;
	}
	if (g_main == MAIN_CHR_GUIDE && down & KEY_B && g_chr_nhist) {
		chr_go(g_chr_hist[--g_chr_nhist]);
		return;
	}
	if (g_main == MAIN_CHR_GUIDE) {
		int most = g_chr_nlines > CHR_SEEN ? g_chr_nlines - CHR_SEEN :
						     0;

		g_chr_top += down & KEY_DDOWN ? 1 : down & KEY_DUP ? -1 : 0;
		g_chr_top += down & KEY_R ? CHR_SEEN :
			     down & KEY_L ? -CHR_SEEN :
					    0;
		g_chr_top = g_chr_top < 0    ? 0 :
			    g_chr_top > most ? most :
					       g_chr_top;
		if (down & KEY_B) {
			page_leave();
			page_enter(g_chr_back);
		}
		return;
	}
	if (down & KEY_B) {
		g_chr_query[0] = 0;
		page_leave();
		page_enter(g_main == MAIN_CHR_AREA ? MAIN_CHR_HOME : MAIN_TOP);
		if (g_main == MAIN_CHR_HOME)
			chr_find_now();
		return;
	}
	if (g_main == MAIN_CHR_HOME && down & KEY_Y) {
		/* Missions, Quests, then the Records when they are here */
		g_chr_kind = g_chr_kind == CHR_MISSIONS ? CHR_QUESTS :
			     roe_ready()		? CHR_KINDS :
							  CHR_MISSIONS;
		chr_find_now();
		g_main_at = g_main_top = 0;
	} else if (g_main == MAIN_CHR_HOME && down & KEY_A && g_main_at < n) {
		g_chr_area = g_main_at;
		g_chr_show = CHR_ALL;
		chr_list();
		page_leave();
		page_enter(MAIN_CHR_AREA);
		g_main_at = g_main_top = 0;
	} else if (g_main == MAIN_CHR_HOME && down & KEY_A && g_main_at > n) {
		chr_open_guide(g_chr_now[g_main_at - n - 1].area,
			       g_chr_now[g_main_at - n - 1].at, MAIN_CHR_HOME);
	} else if (g_main == MAIN_CHR_AREA && down & KEY_SELECT) {
		/* a search, typed with the keyboard over the list */
		g_chr_searching = 1;
		kb_open(1);
	} else if (g_main == MAIN_CHR_AREA && down & KEY_Y) {
		g_chr_show = (g_chr_show + 1) % CHR_FILTERS;
		chr_list();
		g_main_at = g_main_top = 0;
	} else if (g_main == MAIN_CHR_AREA && down & KEY_A &&
		   g_main_at < g_chr_nrows) {
		chr_open_guide(g_chr_area, g_chr_rows[g_main_at],
			       MAIN_CHR_AREA);
	}
}

/*
 * The Main Menu's Forever Offline page: the squad, through the server's
 * own !squad commands, as the kit's menu addon sends them. They go as
 * chat a second apart, each followed by "!squad panel", whose answer
 * comes as "squadpanel:" lines (squad.lua). Those are read here and
 * never reach the log.
 */
enum {
	XC_STATE,
	XC_SET,
	XC_START,
	XC_PAUSE,
	XC_OFF,
	XC_PULLER,
	XC_RANGE,
	XC_REST,
	XC_WANT,
	XC_ROWS
};
/* the camp, as the panel says it */
static int g_camp_on, g_camp_puller, g_camp_paused, g_camp_pulls;
static int g_camp_range = 30, g_camp_rest = 1;
static char g_camp_state[12] = "off";
/* the camp page's choices, sent with A: a mate's place (0: us), yalms */
static int g_xc_puller, g_xc_range = 30;
#define CAMP_RANGE_MIN 10 /* squad.lua CAMP_RANGE_LIMITS */
#define CAMP_RANGE_MAX 500

/*
 * !help's topics (help_command.lua). A topic's lines come as chat in
 * the moment after it is asked for; they fill the text page instead of
 * the log.
 */
static const char *const g_help_topic[][2] = {
	{ "squad", "Your mates" },	  { "gear", "Dressing your squad" },
	{ "fight", "How mates fight" },	  { "camp", "Camping and pulling" },
	{ "chat", "Party chat orders" },  { "bots", "Bot players" },
	{ "me", "Your character" },	  { "addons", "Windows and addons" },
	{ "new", "New in this version" },
};
#define XT_ROWS 96
#define HELP_WAIT_MS 3000
static char g_xt[XT_ROWS][64];
static int g_nxt;
static u64 g_help_until;
static char g_help_title[32];
static int g_xt_back = MAIN_XHELP; /* where B goes from the text page */

/*
 * The mate and squad pages' rows. The _H rows are grey headings that the
 * cursor steps over.
 */
enum {
	XM_CALL,
	XM_GAMBITS,
	XM_H_FIGHT,
	XM_PROLE,
	XM_RANGE,
	XM_AA,
	XM_REST,
	XM_H_JOB,
	XM_JOB,
	XM_SUB,
	XM_H_GEAR,
	XM_GEAR,
	XM_EQUIP,
	XM_UNEQUIP,
	XM_LOCK,
	XM_ROWS
};
/* after the mates */
enum {
	XS_H_ORDERS,
	XS_CALL,
	XS_DISMISS,
	XS_GIVE,
	XS_H_SETTINGS,
	XS_FOLLOW,
	XS_ENGAGE,
	XS_AUTO,
	XS_ROWS
};
/* the fight settings' words, as the !squad commands take them */
static const char *const g_xm_ranges[] = { "auto", "melee", "close", "near",
					   "mid",  "long",  "far" };
static const char *const g_xm_aas[] = { "auto", "on", "off" };
static const char *const g_xs_follows[] = { "normal", "close", "far" };
static const char *const g_xs_engages[] = { "normal", "first" };
static const char *const g_proles[] = { "By job", "Tank",   "Melee",
					"Mage",	  "Ranged", "Healer" };
/*
 * The server does not say these settings, so a row shows only what was
 * sent from it: -1 until then. Rest in fights is off or 10% to 90% MP.
 */
static int g_xm_range = -1, g_xm_aa = -1, g_xm_rest = -1;
static int g_xs_follow = -1, g_xs_engage = -1, g_xs_auto = -1;
/*
 * A value changed with Left/Right goes out once the presses stop for
 * XV_SETTLE_MS: its page and row, or 0 for none
 */
#define XV_SETTLE_MS 800
static int g_xv_page, g_xv_row;
static u64 g_xv_at;
#define XQ_LINES 8
#define XQ_GAP_MS 1000
static char g_xq[XQ_LINES][128];
static u8 g_xq_ask[XQ_LINES]; /* its answer goes to the text page */
static u32 g_xq_first, g_xq_end;
static u64 g_xq_sent;
static struct mate g_pm[MATES], g_pmate;
static int g_npm;
static int g_pm_fresh; /* the next mate line starts the list again */
static int g_auto_equip, g_xm_lock = 1;

static void xq_send(const char *fmt, ...)
{
	va_list ap;

	if (g_xq_end - g_xq_first >= XQ_LINES)
		return;
	g_xq_ask[g_xq_end % XQ_LINES] = 0;
	va_start(ap, fmt);
	vsnprintf(g_xq[g_xq_end++ % XQ_LINES], sizeof(g_xq[0]), fmt, ap);
	va_end(ap);
}

/* a command, then the panel again to show what it changed */
static void xq_command(const char *fmt, ...)
{
	va_list ap;

	if (g_xq_end - g_xq_first >= XQ_LINES - 1)
		return;
	g_xq_ask[g_xq_end % XQ_LINES] = 0;
	va_start(ap, fmt);
	vsnprintf(g_xq[g_xq_end++ % XQ_LINES], sizeof(g_xq[0]), fmt, ap);
	va_end(ap);
	xq_send("!squad panel");
}

/*
 * A command whose answer is text to read: it opens the text page, and
 * the lines that come in the moment after it is sent fill it
 */
static void xq_ask(const char *title, int back, const char *fmt, ...)
{
	va_list ap;

	if (g_xq_end - g_xq_first >= XQ_LINES)
		return;
	g_xq_ask[g_xq_end % XQ_LINES] = 1;
	va_start(ap, fmt);
	vsnprintf(g_xq[g_xq_end++ % XQ_LINES], sizeof(g_xq[0]), fmt, ap);
	va_end(ap);
	snprintf(g_help_title, sizeof(g_help_title), "%s", title);
	g_xt_back = back;
	g_nxt = 0;
	page_leave();
	page_enter(MAIN_XTEXT);
	g_main_at = g_main_top = 0;
}

static void gs_save_tick(void);
static void pk_fill(void);
static void xifo_off_heading(void);
static void xv_flush(void);

/* each frame: the next command, when the last went a moment ago */
static void xifo_tick(void)
{
	const char *line;
	int ask;

	if (g_xv_page && osGetTime() - g_xv_at >= XV_SETTLE_MS)
		xv_flush();
	gs_save_tick();
	if (g_xq_first == g_xq_end || osGetTime() - g_xq_sent < XQ_GAP_MS)
		return;
	ask = g_xq_ask[g_xq_first % XQ_LINES];
	line = g_xq[g_xq_first++ % XQ_LINES];
	if (!strcmp(line, "!squad panel"))
		g_pm_fresh = 1;
	if (ask) {
		g_nxt = 0;
		g_help_until = osGetTime() + HELP_WAIT_MS;
	}
	xi_zone_say(&g_zone, 0, line);
	g_xq_sent = osGetTime();
}

static int job_of(const char *name)
{
	for (size_t j = 1; j < ARRAY_SIZE(g_jobs); ++j)
		if (!strcmp(g_jobs[j], name))
			return (int)j;
	return 0;
}

/*
 * squadpanel:<slot>|<name>|<job>|<level>|<sub or ->|<sub level>|<role>|
 * <mode>|<1 when out>|<switches>, one line a mate. Role and mode are
 * left over from before Rule Sets: the server takes neither now.
 */
static void panel_mate(char **f, int n)
{
	struct mate *m;

	if (n < 9)
		return;
	if (g_pm_fresh) {
		g_npm = 0;
		g_pm_fresh = 0;
	}
	if (g_npm >= MATES)
		return;
	m = &g_pm[g_npm++];
	memset(m, 0, sizeof(*m));
	m->slot = atoi(f[0]);
	snprintf(m->name, sizeof(m->name), "%s", f[1]);
	m->mjob = job_of(f[2]);
	m->level = atoi(f[3]);
	m->sub = job_of(f[4]);
	m->sjob = m->sub;
	m->sub_level = atoi(f[5]);
	m->out = atoi(f[8]);
}

static int xifo_page(int page)
{
	return page >= MAIN_XSQUAD && page <= MAIN_XTEXT;
}

/* camp|<on>|<puller's slot, 0: us>|<paused>|<pulls> */
static void panel_camp(char **f)
{
	g_camp_on = atoi(f[1]);
	g_camp_puller = atoi(f[2]);
	g_camp_paused = atoi(f[3]);
	g_camp_pulls = atoi(f[4]);
	g_xc_puller = 0;
	for (int k = 0; k < g_npm; ++k)
		if (g_pm[k].slot == g_camp_puller)
			g_xc_puller = k + 1;
}

/* a line of a topic asked for, wrapped into the text page's rows */
static int help_line(const struct xi_chat *c)
{
	int start[8], len[8], rows;

	if (!g_help_until || osGetTime() > g_help_until)
		return 0;
	if (c->name[0] &&
	    (g_zone.self_index >= XI_ENTITIES ||
	     strncmp(c->name, g_zone.entity[g_zone.self_index].name,
		     sizeof(c->name))))
		return 0;
	/* each line keeps the window open a moment longer */
	g_help_until = osGetTime() + HELP_WAIT_MS;
	rows = wrap(c->text, LIST_W - 56, start, len, 8);
	for (int i = 0; i < rows && g_nxt < XT_ROWS; ++i)
		snprintf(g_xt[g_nxt++], sizeof(g_xt[0]), "%.*s", len[i],
			 c->text + start[i]);
	if (g_main == MAIN_XTEXT)
		show_main();
	return 1;
}

/*
 * Gambits: a mate's Rule Sets, read and changed with the server's !gsq
 * requests (gambits_squad.lua). Each answer comes as a line in our own
 * name, GSQ|<request>|<kind>|..., and only answers to our own requests
 * are read. A rule is one line of comma fields, "on,TARGET,COND,ARG,
 * COND2,ARG2,kind,NAME,...". The 3DS writes rules in this short form,
 * from lists the server gives for the mate (its catalog). A rule in a
 * longer form keeps its other fields, and the 3DS only moves it and
 * turns it on and off.
 */
#define GS_SETS 48
#define GS_RULES 48
#define GS_RULE 384
/* a save's part: "!gsq x <token> <n> <of> <part>" stays under 120 */
#define GS_CHUNK 90
#define GS_CHUNKS 64
struct gs_set {
	int num, rules;
	char job[4], flags[8], rev[16], name[25];
};
static struct gs_set g_gs[GS_SETS];
static int g_ngs;
static char g_gr[GS_RULES][GS_RULE];
static int g_ngr, g_gr_num, g_gr_dirty, g_gr_warned;
static int g_gr_held = -1; /* the rule Y picked up to move */
static char g_gr_job[4], g_gr_flags[8], g_gr_rev[16], g_gr_name[25];
static char g_gs_said[64];
/* the requests whose answers are awaited, by their numbers */
static int g_gsq_seq, g_gsq_mates, g_gsq_list, g_gsq_get, g_gsq_role;
static int g_gsq_cat, g_gsq_wsl;
static char g_gs_save[GS_CHUNKS * GS_CHUNK + 1];
static int g_gs_token, g_gs_sent, g_gs_parts;

static int gsq_next(void)
{
	g_gs_said[0] = 0;
	return ++g_gsq_seq;
}

static void gs_ask_mates(void)
{
	g_gsq_mates = gsq_next();
	xq_send("!gsq mates %d", g_gsq_mates);
}

static void gs_ask_roles(void)
{
	g_gsq_role = gsq_next();
	xq_send("!gsq prl %d", g_gsq_role);
}

static void gs_ask_list(void)
{
	g_ngs = 0;
	g_gsq_list = gsq_next();
	xq_send("!gsq list %d %s", g_gsq_list, job_name((u8)g_pmate.mjob));
}

static void gs_ask_set(int num)
{
	g_ngr = 0;
	g_gr_dirty = g_gr_warned = 0;
	g_gr_held = -1;
	g_gr_name[0] = 0;
	g_gsq_get = gsq_next();
	xq_send("!gsq get %d %d", g_gsq_get, num);
	snprintf(g_gs_said, sizeof(g_gs_said), "Reading the set...");
}

/*
 * The catalog of the open mate, entries as the server sends them: a kind
 * letter, then "NAME" or "NAME:..." (a condition's argument, an ability's
 * level). Kind w is its weapon skills, from another request.
 */
#define GC_BYTES 8192
#define GC_ITEMS 640
static char g_gc[GC_BYTES];
static u16 g_gc_at[GC_ITEMS];
static char g_gc_kind[GC_ITEMS];
static int g_ngc, g_gc_used, g_gc_slot = -1, g_gc_ws = -1;

static void gs_ask_catalog(void)
{
	if (g_gc_slot == g_pmate.slot)
		return;
	g_ngc = g_gc_used = 0;
	g_gc_slot = g_pmate.slot;
	g_gc_ws = -1;
	g_gsq_cat = ++g_gsq_seq;
	xq_send("!gsq catm %d %d j", g_gsq_cat, g_pmate.slot);
}

/* the weapon skills a mate can use depend on what it holds when out */
static void gs_ask_ws(void)
{
	if (g_gc_ws == g_pmate.slot || !g_pmate.out)
		return;
	g_gc_ws = g_pmate.slot;
	g_gsq_wsl = ++g_gsq_seq;
	xq_send("!gsq wsl %d %d", g_gsq_wsl, g_pmate.slot);
}

static void gc_add(char kind, const char *entry)
{
	size_t len = strlen(entry) + 1;

	if (g_ngc >= GC_ITEMS || g_gc_used + len > sizeof(g_gc) || !entry[0])
		return;
	g_gc_kind[g_ngc] = kind;
	g_gc_at[g_ngc++] = (u16)g_gc_used;
	memcpy(g_gc + g_gc_used, entry, len);
	g_gc_used += (int)len;
}

static const char *gc_entry(int k)
{
	return g_gc + g_gc_at[k];
}

/*
 * A line of entries split by ','. A weapon skill comes as "<id>:<name>",
 * and the rule takes the name.
 */
static void gc_line(char kind, char *list)
{
	char *p = list, *next;

	for (; p; p = next) {
		next = strchr(p, ',');
		if (next)
			*next++ = 0;
		if (kind == 'w' && strchr(p, ':'))
			p = strchr(p, ':') + 1;
		gc_add(kind, p);
	}
}

/* the catalog entry of kind for name, or NULL */
static const char *gc_find(char kind, const char *name)
{
	size_t len = strlen(name);

	for (int k = 0; k < g_ngc; ++k) {
		const char *e = gc_entry(k);

		if (g_gc_kind[k] == kind && !strncmp(e, name, len) &&
		    (e[len] == ':' || !e[len]))
			return e;
	}
	return NULL;
}

static const char *gs_set_name(int num)
{
	static char name[16];

	for (int k = 0; k < g_ngs; ++k)
		if (g_gs[k].num == num)
			return g_gs[k].name;
	snprintf(name, sizeof(name), "Set %d", num);
	return name;
}

static void gs_copy(char *to, size_t size, const char *from)
{
	snprintf(to, size, "%s", from);
	for (char *p = to; *p; ++p)
		if (*p == '_')
			*p = ' ';
}

/* rule|<i>|<segment>/<segments>|<text>: a long rule comes in parts */
static void gs_rule(char **f, int n)
{
	int i = atoi(f[2]) - 1, seg = atoi(f[3]);
	size_t len;

	if (n < 5 || i < 0 || i >= GS_RULES)
		return;
	if (i >= g_ngr)
		g_ngr = i + 1;
	if (seg <= 1)
		g_gr[i][0] = 0;
	len = strlen(g_gr[i]);
	if (len + strlen(f[4]) >= sizeof(g_gr[i]))
		snprintf(g_gr[i], sizeof(g_gr[i]), "?");
	else if (g_gr[i][0] != '?')
		snprintf(g_gr[i] + len, sizeof(g_gr[i]) - len, "%s", f[4]);
}

static void gs_mate_line(char **f, int n)
{
	if (n >= 9 && atoi(f[2]) == g_pmate.slot)
		g_pmate.set = atoi(f[8]);
}

static void gs_set_line(char **f, int n)
{
	struct gs_set *s;

	if (n < 9 || g_ngs >= GS_SETS)
		return;
	s = &g_gs[g_ngs++];
	s->num = atoi(f[2]);
	snprintf(s->job, sizeof(s->job), "%s", f[3]);
	s->rules = atoi(f[4]);
	snprintf(s->flags, sizeof(s->flags), "%s", f[5]);
	snprintf(s->rev, sizeof(s->rev), "%s", f[6]);
	gs_copy(s->name, sizeof(s->name), f[8]);
}

/* hdr|<num>|<job>|<flags>|<rev>|<id>|<name> */
static void gs_head_line(char **f, int n)
{
	if (n < 8)
		return;
	g_ngr = 0;
	g_gr_num = atoi(f[2]);
	snprintf(g_gr_job, sizeof(g_gr_job), "%s", f[3]);
	snprintf(g_gr_flags, sizeof(g_gr_flags), "%s", f[4]);
	snprintf(g_gr_rev, sizeof(g_gr_rev), "%s", f[5]);
	gs_copy(g_gr_name, sizeof(g_gr_name), f[7]);
}

/* ok|<num>|<rev>|<id>: the save went in, as this set's new revision */
static void gs_saved(char **f, int n)
{
	g_gs_parts = 0;
	if (n < 4)
		return;
	g_gr_num = atoi(f[2]);
	snprintf(g_gr_rev, sizeof(g_gr_rev), "%s", f[3]);
	snprintf(g_gr_flags, sizeof(g_gr_flags), "o");
	g_gr_dirty = 0;
	gs_ask_list();
	snprintf(g_gs_said, sizeof(g_gs_said), "Saved as set %d.", g_gr_num);
}

static void gsq_line(const char *text)
{
	char line[160], *f[16], *p;
	int n = 0, id;

	snprintf(line, sizeof(line), "%s", text);
	for (p = line; n < (int)ARRAY_SIZE(f);) {
		f[n++] = p;
		p = strchr(p, '|');
		if (!p)
			break;
		*p++ = 0;
	}
	if (n < 2)
		return;
	id = atoi(f[0]);
	if (g_gs_parts && id == g_gs_token && !strcmp(f[1], "ok")) {
		gs_saved(f, n);
	} else if (!strcmp(f[1], "err") && n >= 4 &&
		   (id == g_gsq_mates || id == g_gsq_list || id == g_gsq_get ||
		    id == g_gsq_role || id == g_gs_token || id == g_gsq_cat ||
		    id == g_gsq_wsl)) {
		if (id == g_gs_token)
			g_gs_parts = 0;
		if (id == g_gsq_cat)
			g_gc_slot = -1;
		snprintf(g_gs_said, sizeof(g_gs_said), "%s", f[3]);
	} else if (id == g_gsq_cat && !strcmp(f[1], "cat") && n >= 5) {
		gc_line(f[3][0], f[4]);
	} else if (id == g_gsq_wsl && !strcmp(f[1], "wsl") && n >= 3) {
		gc_line('w', f[2]);
	} else if (id == g_gsq_mates && !strcmp(f[1], "mate")) {
		gs_mate_line(f, n);
	} else if (id == g_gsq_list && !strcmp(f[1], "set")) {
		gs_set_line(f, n);
	} else if (id == g_gsq_get && !strcmp(f[1], "hdr")) {
		gs_head_line(f, n);
	} else if (id == g_gsq_get && !strcmp(f[1], "rule")) {
		gs_rule(f, n);
	} else if (id == g_gsq_get && !strcmp(f[1], "held") && n >= 3) {
		/*
		 * A row the server keeps aside. The 3DS cannot read it,
		 * so the set cannot be saved from here.
		 */
		gs_rule((char *[]){ f[0], f[1], f[2], "1/1", "?" }, 5);
	} else if (id == g_gsq_role && !strcmp(f[1], "pr") && n >= 7 &&
		   atoi(f[2]) == g_pmate.slot) {
		g_pmate.prole = atoi(f[6]);
	} else if (id == g_gsq_get && !strcmp(f[1], "end")) {
		g_gs_said[0] = 0;
	} else if (id == g_gsq_wsl && !strcmp(f[1], "end") && n >= 4 &&
		   !atoi(f[3])) {
		/* ask again next time: a level up may bring the first one */
		g_gc_ws = -1;
		snprintf(g_gs_said, sizeof(g_gs_said),
			 "%s has no weapon skills yet.", g_pmate.name);
	}
	/* an open list of the catalog's entries takes what came */
	if (g_main == MAIN_XGPICK && (id == g_gsq_cat || id == g_gsq_wsl))
		pk_fill();
	if (xifo_page(g_main))
		show_main();
}

/*
 * The open set as a save: "num,rev,JOB,rules,name", then the rules, all
 * split by ';'. Num 0 and rev "-" make a new set.
 */
static int gs_pack(int num, const char *rev, const char *name)
{
	size_t size = sizeof(g_gs_save), at;

	at = (size_t)snprintf(g_gs_save, size, "%d,%s,%s,%d,%s", num, rev,
			      g_gr_job, g_ngr, name);
	for (int k = 0; k < g_ngr && at < size; ++k)
		at += (size_t)snprintf(g_gs_save + at, size - at, ";%s",
				       g_gr[k]);
	if (at >= size - 1)
		return 0;
	g_gs_token = 10000 + (int)(osGetTime() % 90000);
	g_gs_parts = (int)((at + GS_CHUNK - 1) / GS_CHUNK);
	g_gs_sent = 0;
	return 1;
}

/* the next part of a save, once the queue has gone out */
static void gs_save_tick(void)
{
	if (g_gs_sent >= g_gs_parts || g_xq_first != g_xq_end)
		return;
	xq_send("!gsq x %d %d %d %.*s", g_gs_token, g_gs_sent + 1, g_gs_parts,
		GS_CHUNK, g_gs_save + (size_t)g_gs_sent * GS_CHUNK);
	++g_gs_sent;
}

/* 1 when text is the panel's, read and not to be shown */
static int panel_line(const char *text)
{
	char line[160], *f[12], *p;
	int n = 0;

	if (!strncmp(text, "GSQ|", 4)) {
		gsq_line(text + 4);
		return 1;
	}
	if (strncmp(text, "squadpanel:", 11))
		return 0;
	snprintf(line, sizeof(line), "%s", text + 11);
	for (p = line; n < (int)ARRAY_SIZE(f);) {
		f[n++] = p;
		p = strchr(p, '|');
		if (!p)
			break;
		*p++ = 0;
	}
	if (isdigit((unsigned char)f[0][0]))
		panel_mate(f, n);
	else if (!strcmp(f[0], "camp") && n >= 5)
		panel_camp(f);
	else if (!strcmp(f[0], "campst") && n >= 4)
		snprintf(g_camp_state, sizeof(g_camp_state), "%s", f[3]);
	else if (!strcmp(f[0], "camprange") && n >= 2)
		g_xc_range = g_camp_range = atoi(f[1]);
	else if (!strcmp(f[0], "adv") && n >= 3)
		g_camp_rest = atoi(f[2]);
	else if (!strcmp(f[0], "auto") && n >= 2)
		g_auto_equip = atoi(f[1]);
	if (!strcmp(f[0], "auto"))
		g_xs_auto = -1;
	if (g_main == MAIN_XMATE)
		xmate_again();
	xifo_off_heading();
	if (xifo_page(g_main))
		show_main();
	return 1;
}

/*
 * Co-op: friends visiting this world, as the launcher's CO-OP page hosts
 * them. The service runs the kit's host, for the world's own account
 * only, and answers with the invite and the visitors.
 */
struct co_visitor {
	char guest[40], name[16], state[12];
	int online;
};
static struct co_visitor g_co_v[8];
static int g_co_nv, g_co_hosting, g_co_closing;
static int g_co_doomed = -1; /* the visitor A asked to kick, once more */
static char g_co_invite[300], g_co_world[32], g_co_said[160];
/* the Hub's short code for the invite, when it keeps one */
static char g_co_short[24];
static int g_co_text; /* the invite page shows the codes as text */
enum { CO_HOST, CO_INVITE, CO_JOIN, CO_ROWS };

static void co_join(int scan);
/* the largest QR code the invite takes: 57 modules a side */
#define CO_QR_MOST 10

static int co_ask(const char *fields)
{
	static char reply[4096];
	const char *at = NULL;
	char o[256], err[160];

	g_co_doomed = -1;
	g_co_said[0] = 0;
	if (!net_xifo(&g_login, fields, reply, sizeof(reply), err,
		      sizeof(err))) {
		snprintf(g_co_said, sizeof(g_co_said), "%s", err);
		return 0;
	}
	g_co_hosting = json_true(reply, "hosting");
	g_co_closing = json_true(reply, "closing");
	json_str(reply, "invite", g_co_invite, sizeof(g_co_invite));
	g_co_short[0] = 0;
	json_str(reply, "short", g_co_short, sizeof(g_co_short));
	json_str(reply, "world", g_co_world, sizeof(g_co_world));
	g_co_nv = 0;
	while (g_co_nv < (int)ARRAY_SIZE(g_co_v) &&
	       json_each(reply, "visitors", &at, o, sizeof(o))) {
		struct co_visitor *v = &g_co_v[g_co_nv++];

		memset(v, 0, sizeof(*v));
		json_str(o, "guest", v->guest, sizeof(v->guest));
		json_str(o, "name", v->name, sizeof(v->name));
		json_str(o, "state", v->state, sizeof(v->state));
		v->online = json_true(o, "online");
	}
	at = NULL;
	if (json_find(reply, "still") &&
	    json_each(reply, "still", &at, o, sizeof(o)))
		snprintf(g_co_said, sizeof(g_co_said),
			 "Visitors still playing go home when they log out.");
	return 1;
}

static void xcoop_row(int k, struct row *r)
{
	const struct co_visitor *v = &g_co_v[k - CO_ROWS];

	switch (k) {
	case CO_HOST:
		snprintf(r->left, sizeof(r->left), "Hosting");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_co_hosting ? "On" :
			 g_co_closing ? "Closing" :
					"Off");
		r->colour = UI_GOLD;
		return;
	case CO_INVITE:
		snprintf(r->left, sizeof(r->left), "Invite");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_co_hosting ? "A: show the code" : "Hosting is off");
		r->colour = g_co_hosting ? UI_WHITE : UI_GREY;
		return;
	case CO_JOIN:
		snprintf(r->left, sizeof(r->left), "Join a world");
		snprintf(r->right, sizeof(r->right), "A: type  Y: scan");
		r->colour = g_xifo_away ? UI_GREY : UI_WHITE;
		return;
	default:
		break;
	}
	if (k - CO_ROWS >= g_co_nv) {
		snprintf(r->left, sizeof(r->left), "%.63s", g_co_said);
		r->colour = UI_GREY;
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s", v->name);
	snprintf(r->right, sizeof(r->right), "%s",
		 k - CO_ROWS == g_co_doomed ? "A again: kick" :
		 v->online		    ? "Playing" :
		 !strcmp(v->state, "left")  ? "Going home" :
					      "Away");
	r->colour = k - CO_ROWS == g_co_doomed ? BAD_COLOUR : UI_WHITE;
}

static int xcoop_rows(void)
{
	return CO_ROWS + g_co_nv + (g_co_said[0] != 0);
}

static void xcoop_pad(u32 down)
{
	char f[96], name[16];
	int k = g_main_at - CO_ROWS;

	if (g_xifo_away)
		return;

	if (g_main_at == CO_JOIN && down & (KEY_A | KEY_Y)) {
		co_join(!!(down & KEY_Y));
	} else if (down & KEY_Y) {
		co_ask("\"do\":\"host_status\"");
	} else if (!(down & KEY_A)) {
		return;
	} else if (g_main_at == CO_HOST) {
		co_ask(g_co_hosting ? "\"do\":\"host_off\"" :
				      "\"do\":\"host_on\"");
	} else if (g_main_at == CO_INVITE) {
		/* asked again: the short code comes after hosting starts */
		if (g_co_hosting && co_ask("\"do\":\"host_status\"") &&
		    g_co_hosting) {
			page_leave();
			page_enter(MAIN_XQR);
			g_co_text = 0;
		}
	} else if (k < g_co_nv && g_co_doomed != k) {
		g_co_doomed = k;
	} else if (k < g_co_nv) {
		snprintf(f, sizeof(f),
			 "\"do\":\"host_kick\",\"guest\":\"%.40s\"",
			 g_co_v[k].guest);
		snprintf(name, sizeof(name), "%s", g_co_v[k].name);
		if (co_ask(f))
			snprintf(g_co_said, sizeof(g_co_said),
				 "%s is being kicked.", name);
	}
	show_main();
}

/* the invite as text: the short code, and the long one wrapped */
static void xqr_text(void)
{
	int start[8], len[8], n;
	char line[64];

	ui_print(12, 36, "Short code", UI_GREY);
	ui_print(12, 54, g_co_short[0] ? g_co_short : "Not made yet",
		 g_co_short[0] ? UI_GOLD : UI_GREY);
	ui_print(12, 86, "Long code", UI_GREY);
	n = wrap(g_co_invite, UI_W - 24, start, len, 7);
	for (int k = 0; k < n; ++k) {
		snprintf(line, sizeof(line), "%.*s", len[k],
			 g_co_invite + start[k]);
		ui_print(12, 104 + 16 * k, line, UI_WHITE);
	}
}

/*
 * The invite as a QR code, for a friend's 3DS or phone to read, with the
 * short code under it. Y shows both codes as text, to type in.
 */
static void page_xqr(void)
{
	static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(CO_QR_MOST)];
	uint8_t work[sizeof(qr)];
	float x0, y0, s;
	int n;

	backdrop(g_co_world, "");
	if (g_co_text) {
		xqr_text();
	} else if (!qrcodegen_encodeText(g_co_invite, work, qr,
					 qrcodegen_Ecc_LOW,
					 qrcodegen_VERSION_MIN, CO_QR_MOST,
					 qrcodegen_Mask_AUTO, true)) {
		ui_print(12, 40, "The invite is too long for a code.",
			 BAD_COLOUR);
	} else {
		n = qrcodegen_getSize(qr);
		/* whole pixels a module, with four modules of white round */
		s = (float)(150 / (n + 8));
		x0 = (UI_W - s * (n + 8)) / 2;
		y0 = 28;
		ui_fill(x0, y0, x0 + s * (n + 8), y0 + s * (n + 8),
			0xFFFFFFFFu);
		for (int y = 0; y < n; ++y)
			for (int x = 0; x < n; ++x)
				if (qrcodegen_getModule(qr, x, y))
					ui_fill(x0 + s * (x + 4),
						y0 + s * (y + 4),
						x0 + s * (x + 5),
						y0 + s * (y + 5), 0x000000FFu);
		if (g_co_short[0])
			ui_print((UI_W - ui_print_width(g_co_short)) / 2,
				 y0 + s * (n + 8) + 8, g_co_short, UI_GOLD);
	}
	ui_print(12, 218,
		 keys_named(g_co_text ? "Y: the QR code  B: back" :
					"Y: as text  B: back"),
		 UI_GREY);
	ui_show(1);
}

static const char *puller_name(int k)
{
	return k ? g_pm[k - 1].name : "You";
}

static void xcamp_row(int k, struct row *r)
{
	static const char *const what[] = {
		"Camp",	      "Set camp here", "Start pulling",
		"",	      "Lift the camp", "Who pulls",
		"Pull range", "Rest at camp",  "What to pull",
	};

	snprintf(r->left, sizeof(r->left), "%s", what[k]);
	switch (k) {
	case XC_STATE:
		if (g_camp_on)
			snprintf(r->right, sizeof(r->right), "%s, %d pulls",
				 g_camp_paused ? "paused" : g_camp_state,
				 g_camp_pulls);
		else
			snprintf(r->right, sizeof(r->right), "none");
		r->colour = UI_GOLD;
		break;
	case XC_PAUSE:
		snprintf(r->left, sizeof(r->left), "%s",
			 g_camp_paused ? "Resume pulls" : "Pause pulls");
		break;
	case XC_PULLER:
		snprintf(r->right, sizeof(r->right), "%s",
			 puller_name(g_xc_puller));
		break;
	case XC_RANGE:
		snprintf(r->right, sizeof(r->right), "%d yalms", g_xc_range);
		break;
	case XC_REST:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_camp_rest ? "On" : "Off");
		break;
	case XC_WANT:
		snprintf(r->right, sizeof(r->right), "A: type a name");
		break;
	default:
		break;
	}
}

static void xhelp_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s", g_help_topic[k][1]);
	snprintf(r->right, sizeof(r->right), "!help %s", g_help_topic[k][0]);
}

static void xtext_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s", g_xt[k]);
}

/* a grey heading of the mate and squad pages, which the cursor skips */
#define XH_COLOUR 0x8CB4E8FFu

static int xifo_heading(int k)
{
	if (g_main == MAIN_XSQUAD)
		return k - g_npm == XS_H_ORDERS || k - g_npm == XS_H_SETTINGS;
	if (g_main == MAIN_XMATE)
		return k == XM_H_FIGHT || k == XM_H_JOB || k == XM_H_GEAR;
	return 0;
}

/* "< value >": Left/Right change it */
static void xv_value(struct row *r, const char *value)
{
	snprintf(r->right, sizeof(r->right), "< %.24s >", value);
}

static void xsquad_row(int k, struct row *r)
{
	static const char *const more[] = {
		"Orders",	  "  Call all",	    "  Dismiss all",
		"  Give an item", "Squad settings", "  Follow",
		"  Join fights",  "  Auto-equip",
	};
	const struct mate *m = &g_pm[k];
	int auto_on = g_xs_auto < 0 ? g_auto_equip : g_xs_auto;

	if (k >= g_npm) {
		snprintf(r->left, sizeof(r->left), "%s", more[k - g_npm]);
		r->colour = xifo_heading(k) ? XH_COLOUR : UI_WHITE;
		if (k - g_npm == XS_AUTO)
			xv_value(r, auto_on ? "On" : "Off");
		else if (k - g_npm == XS_FOLLOW)
			xv_value(r, g_xs_follow < 0 ?
					    "-" :
					    g_xs_follows[g_xs_follow]);
		else if (k - g_npm == XS_ENGAGE)
			xv_value(r, g_xs_engage < 0 ? "-" :
				    g_xs_engage	    ? "When you engage" :
						      "After your swing");
		return;
	}
	r->job = (u8)(m->mjob + 1);
	snprintf(r->left, sizeof(r->left), "%s", m->name);
	if (m->sub)
		snprintf(r->right, sizeof(r->right), "%s%d/%s%d",
			 job_name((u8)m->mjob), m->level, job_name((u8)m->sub),
			 m->sub_level);
	else
		snprintf(r->right, sizeof(r->right), "%s%d",
			 job_name((u8)m->mjob), m->level);
	r->colour = m->out ? UI_GOLD : UI_GREY;
}

static void xmate_row(int k, struct row *r)
{
	static const char *const what[] = {
		"",
		"Gambits",
		"Fight",
		"  Party role",
		"  Distance",
		"  Auto-attack",
		"  Rest in fights",
		"Job",
		"  Main job",
		"  Support job",
		"Gear",
		"  Gear worn",
		"  Equip an item",
		"  Take all gear off",
		"  Gear lock",
	};
	const struct mate *m = &g_pmate;
	char rest[24];

	snprintf(r->left, sizeof(r->left), "%s", what[k]);
	if (xifo_heading(k))
		r->colour = XH_COLOUR;
	switch (k) {
	case XM_CALL:
		snprintf(r->left, sizeof(r->left), "%s",
			 m->out ? "Dismiss" : "Call");
		r->colour = UI_GOLD;
		break;
	case XM_GAMBITS:
		snprintf(r->right, sizeof(r->right), "%s >",
			 m->set > 0 ? gs_set_name(m->set) : "Job rules");
		r->colour = UI_GOLD;
		break;
	case XM_PROLE:
		xv_value(r,
			 m->prole >= 0 && m->prole < (int)ARRAY_SIZE(g_proles) ?
				 g_proles[m->prole] :
				 "Several");
		break;
	case XM_RANGE:
		xv_value(r, g_xm_range < 0 ? "-" : g_xm_ranges[g_xm_range]);
		break;
	case XM_AA:
		xv_value(r, g_xm_aa < 0 ? "-" : g_xm_aas[g_xm_aa]);
		break;
	case XM_REST:
		snprintf(rest, sizeof(rest), "MP below %d%%", g_xm_rest * 10);
		xv_value(r, g_xm_rest < 0 ? "-" : g_xm_rest ? rest : "Off");
		break;
	case XM_JOB:
		xv_value(r, job_name((u8)m->mjob));
		break;
	case XM_SUB:
		xv_value(r, m->sjob ? job_name((u8)m->sjob) : "None");
		break;
	case XM_LOCK:
		xv_value(r, g_xm_lock ? "Lock all" : "Unlock all");
		break;
	default:
		break;
	}
}

/* "CURE_II" as "Cure II", the way the desktop editor names things */
static void gs_pretty(char *out, size_t size, const char *name)
{
	size_t at = 0;
	int first = 1, roman = 0;

	for (const char *p = name; *p && at + 1 < size; ++p) {
		if (*p == '_') {
			out[at++] = ' ';
			first = 1;
			continue;
		}
		if (first)
			roman = strspn(p, "IVX") == strcspn(p, "_");
		out[at++] = first || roman ? *p : (char)tolower((u8)*p);
		first = 0;
	}
	out[at] = 0;
}

/*
 * The editor's targets, conditions and actions in short words, for a row
 * of the bottom screen. A condition reads prefix, argument, suffix; one
 * with no suffix takes no argument. Anything else is shown by its name.
 */
static const char *const g_gs_targets[][2] = {
	{ "SELF", "Self" },
	{ "PARTY", "Party" },
	{ "PARTY_LOWEST_HPP", "Party, lowest HP" },
	{ "TANK", "Tank" },
	{ "CASTER", "Mage" },
	{ "MELEE", "Melee" },
	{ "RANGED", "Ranged" },
	{ "TOP_ENMITY", "Has aggro" },
	{ "TARGET", "Enemy" },
	{ "MASTER", "You" },
	{ "TRIGGER_SELF_ACTION_TARGET", "Self, on enemy" },
	{ "ENEMY_ADD", "Add" },
	{ "PARTY_FALLEN", "Fallen member" },
	{ "MAIN_TANK", "Main tank" },
	{ "OFF_TANK", "Off tank" },
	{ "HEALER", "Healer" },
};
static const char *const g_gs_conds[][3] = {
	{ "ALWAYS", "Always", NULL },
	{ "HPP_LT", "HP < ", "%" },
	{ "HPP_GTE", "HP >= ", "%" },
	{ "MPP_LT", "MP < ", "%" },
	{ "MPP_GTE", "MP >= ", "%" },
	{ "TP_LT", "TP < ", "" },
	{ "TP_GTE", "TP >= ", "" },
	{ "LVL_LT", "Level < ", "" },
	{ "LVL_GTE", "Level >= ", "" },
	{ "HP_MISSING", "HP missing >= ", "" },
	{ "HAS_MP_MPP_LT", "MP < ", "% (mages)" },
	{ "HAS_MP_MPP_GTE", "MP >= ", "% (mages)" },
	{ "RANDOM", "", "% chance" },
	{ "TIMER", "Every ", "s" },
	{ "STATUS", "Has ", "" },
	{ "NOT_STATUS", "No ", "" },
	{ "JA_ON_COOLDOWN", "", " on cooldown" },
	{ "JA_READY", "", " ready" },
	{ "ENEMY_NAMED", "Enemy is ", "" },
	{ "WEAK_TO", "Weak to ", "" },
	{ "HATE_LT", "Hate < ", "%" },
	{ "HATE_GTE", "Hate >= ", "%" },
	{ "HAS_TOP_ENMITY", "Has aggro", NULL },
	{ "NOT_HAS_TOP_ENMITY", "No aggro", NULL },
	{ "OUT_OF_COMBAT", "Out of combat", NULL },
	{ "SC_AVAILABLE", "Skillchain open", NULL },
	{ "MB_AVAILABLE", "Burst window", NULL },
	{ "READYING_WS", "Readying a WS", NULL },
	{ "READYING_MS", "Readying a TP move", NULL },
	{ "CASTING_MA", "Casting", NULL },
	{ "CASTING_DEBUFF", "Casting a debuff", NULL },
	{ "ERASABLE", "Erasable debuff", NULL },
	{ "DISPELLABLE", "Dispellable buff", NULL },
	{ "PT_HAS_TANK", "Party has a tank", NULL },
	{ "NOT_PT_HAS_TANK", "No tank in party", NULL },
	{ "HAS_PET", "Pet out", NULL },
	{ "NOT_HAS_PET", "No pet", NULL },
	{ "IN_MELEE_REACH", "In melee reach", NULL },
	{ "NOT_IN_MELEE_REACH", "Out of melee reach", NULL },
};
/* an action by its kind letter; "" for a kind that names its spell */
static const char *const g_gs_kinds[][2] = {
	{ "f", "Best " },
	{ "s", "" },
	{ "j", "" },
	{ "r", "Ranged attack" },
	{ "n", "Best nuke" },
	{ "b", "Magic burst" },
	{ "c", "Burst, tier " },
	{ "g", "Best -ga nuke" },
	{ "p", "" },
	{ "e", "Best Enspell" },
	{ "i", "" },
	{ "t", "" },
	{ "w", "" },
	{ "h", "Cure to fit" },
	{ "a", "Remove ailment" },
	{ "z", "Erase" },
	{ "x", "Shot: " },
	{ "k", "SA/TA, then WS" },
};

static void gs_cond_text(char *out, size_t size, char *cond, const char *arg)
{
	char a[40];

	/* ".S", ".E" and ".O" say whom it is checked on, and "or" */
	cond[strcspn(cond, ".")] = 0;
	gs_pretty(a, sizeof(a), arg);
	for (size_t k = 0; k < ARRAY_SIZE(g_gs_conds); ++k) {
		if (strcmp(g_gs_conds[k][0], cond))
			continue;
		if (!g_gs_conds[k][2])
			snprintf(out, size, "%s", g_gs_conds[k][1]);
		else
			snprintf(out, size, "%s%s%s", g_gs_conds[k][1], a,
				 g_gs_conds[k][2]);
		return;
	}
	gs_pretty(out, size, cond);
	if (a[0])
		snprintf(out + strlen(out), size - strlen(out), " %s", a);
}

/* a rule as "Target: condition" on the left, its action on the right */
static void gs_rule_text(const char *rule, struct row *r)
{
	char text[GS_RULE], *f[8] = { 0 }, *p = text, cond[48], what[32];
	const char *target, *kind = "";
	int n = 0;

	snprintf(text, sizeof(text), "%s", rule);
	while (n < 8 && p) {
		f[n++] = p;
		p = strchr(p, ',');
		if (p)
			*p++ = 0;
	}
	if (n < 8) {
		snprintf(r->left, sizeof(r->left),
			 "(a rule only the PC shows)");
		return;
	}
	f[1][strcspn(f[1], ".-")] = 0;
	target = f[1];
	for (size_t k = 0; k < ARRAY_SIZE(g_gs_targets); ++k)
		if (!strcmp(g_gs_targets[k][0], f[1]))
			target = g_gs_targets[k][1];
	gs_cond_text(cond, sizeof(cond), f[2], f[3]);
	snprintf(r->left, sizeof(r->left), "%s: %s%s", target, cond,
		 f[4][0] ? " +" : "");
	for (size_t k = 0; k < ARRAY_SIZE(g_gs_kinds); ++k)
		if (!strcmp(g_gs_kinds[k][0], f[6]))
			kind = g_gs_kinds[k][1];
	gs_pretty(what, sizeof(what), f[7]);
	snprintf(r->right, sizeof(r->right), "%s%s", kind, what);
}

/* row 0 is the job's own rules, then the sets made for this job, then new */
static int xgsets_rows(void)
{
	return 2 + g_ngs + (g_gs_said[0] ? 1 : 0);
}

static void xgsets_row(int k, struct row *r)
{
	const struct gs_set *s = &g_gs[k - 1];
	int on = k ? g_pmate.set == s->num : g_pmate.set <= 0;

	if (k == g_ngs + 1) {
		snprintf(r->left, sizeof(r->left), "+ New gambit set");
		r->colour = UI_GOLD;
		return;
	}
	if (k > g_ngs) {
		snprintf(r->left, sizeof(r->left), "%s", g_gs_said);
		r->colour = UI_GREY;
		return;
	}
	if (!k) {
		snprintf(r->left, sizeof(r->left), "Job rules (built in)");
	} else {
		snprintf(r->left, sizeof(r->left), "%s", s->name);
		snprintf(r->right, sizeof(r->right), "%d rule%s%s", s->rules,
			 s->rules == 1 ? "" : "s",
			 strchr(s->flags, 'o') ? "" : ", copy");
	}
	if (on)
		snprintf(r->right + strlen(r->right),
			 sizeof(r->right) - strlen(r->right), "%sin use",
			 r->right[0] ? ", " : "");
	r->colour = on ? UI_GOLD : UI_WHITE;
}

/* the rules, then: add one, use this set, save it */
#define GS_MAX 32 /* the rules a set may hold (squad_editor.lua MAX_RULES) */
#define RULE_ON 0x3C9A50FFu
#define RULE_OFF 0x404050FFu
enum { XG_ADD, XG_USE, XG_SAVE, XG_ROWS };

static int xgrules_rows(void)
{
	return g_ngr + XG_ROWS + (g_gs_said[0] ? 1 : 0);
}

/* a rule's row: its number lit green when it is on, as in FFXII */
static void xgrules_row(int k, struct row *r)
{
	if (k < g_ngr) {
		snprintf(r->tag, sizeof(r->tag), "%d", (k + 1) % 100);
		r->tag_colour = g_gr[k][0] == '1' ? RULE_ON : RULE_OFF;
		if (g_gr[k][0] == '?')
			snprintf(r->left, sizeof(r->left),
				 "(a rule only the PC shows)");
		else
			gs_rule_text(g_gr[k], r);
		r->colour = k == g_gr_held    ? UI_GOLD :
			    g_gr[k][0] == '1' ? UI_WHITE :
						UI_GREY;
		return;
	}
	switch (k - g_ngr) {
	case XG_ADD:
		snprintf(r->left, sizeof(r->left), "+ Add a gambit");
		if (g_ngr >= GS_MAX)
			snprintf(r->right, sizeof(r->right), "full");
		r->colour = UI_GOLD;
		break;
	case XG_USE:
		snprintf(r->left, sizeof(r->left), "Use for %s", g_pmate.name);
		if (g_gr_num && g_pmate.set == g_gr_num)
			snprintf(r->right, sizeof(r->right), "in use");
		r->colour = UI_GOLD;
		break;
	case XG_SAVE:
		snprintf(r->left, sizeof(r->left), "%s",
			 strchr(g_gr_flags, 'o') ? "Save" :
						   "Save as a new set");
		if (g_gs_parts)
			snprintf(r->right, sizeof(r->right), "sending %d/%d",
				 g_gs_sent, g_gs_parts);
		else if (g_gr_dirty)
			snprintf(r->right, sizeof(r->right), "changed");
		r->colour = g_gr_dirty ? UI_GOLD : UI_GREY;
		break;
	default:
		snprintf(r->left, sizeof(r->left), "%s", g_gs_said);
		r->colour = UI_GREY;
		break;
	}
}

/*
 * The rule open in the editor, field by field, and the fields after its
 * action as they came (",RETRY,LEVEL,ID"). A rule with more fields than
 * the short form has is only shown.
 */
enum { GF_ON, GF_TARGET, GF_C1, GF_A1, GF_C2, GF_A2, GF_KIND, GF_NAME, GF_N };
enum { GE_TARGET, GE_IF, GE_AND, GE_DO, GE_WHAT, GE_DONE, GE_DELETE, GE_ROWS };
static char g_ge[GF_N][40];
static char g_ge_rest[GS_RULE];
static int g_ge_index, g_ge_long;
static int g_ge_chain; /* a new rule: each pick opens the next list */
/* the actions offered; s, f, j and w name what they use */
static const char *const g_ge_kinds[][2] = {
	{ "s", "Spell" },	  { "f", "Best of a family" },
	{ "j", "Ability" },	  { "w", "Weapon skill" },
	{ "r", "Ranged attack" }, { "n", "Best nuke" },
	{ "b", "Magic burst" },
};
/* squad_editor.lua COMMON_EFFECTS, and the warrior's own */
static const char *const g_ge_effects[] = {
	"PROTECT", "SHELL",	 "REGEN",     "HASTE",	 "STONESKIN",
	"BLINK",   "COPY_IMAGE", "AQUAVEIL",  "REFRESH", "RERAISE",
	"POISON",  "PARALYSIS",	 "BLINDNESS", "SILENCE", "PETRIFICATION",
	"DISEASE", "PLAGUE",	 "CURSE_I",   "SLEEP_I", "SLOW",
	"WEIGHT",  "BIND",	 "BIO",	      "DIA",	 "DOOM",
	"BERSERK", "AGGRESSOR",	 "DEFENDER",  "WARCRY",	 "PHALANX",
};

static int ge_named(const char *kind)
{
	return kind[0] && strchr("sfjw", kind[0]);
}

static void ge_open(int index)
{
	char text[GS_RULE], *p = text, *next;
	int n = 0, fields = GF_N;

	memset(g_ge, 0, sizeof(g_ge));
	g_ge_rest[0] = 0;
	g_ge_index = index;
	g_ge_long = 0;
	if (index >= g_ngr) {
		snprintf(g_ge[GF_ON], sizeof(g_ge[0]), "1");
		snprintf(g_ge[GF_TARGET], sizeof(g_ge[0]), "SELF");
		snprintf(g_ge[GF_C1], sizeof(g_ge[0]), "ALWAYS");
		snprintf(g_ge_rest, sizeof(g_ge_rest), ",");
		return;
	}
	snprintf(text, sizeof(text), "%s", g_gr[index]);
	for (; p && n < GF_N; ++n, p = next) {
		next = strchr(p, ',');
		if (next)
			*next++ = 0;
		if (strlen(p) >= sizeof(g_ge[0]))
			g_ge_long = 1;
		snprintf(g_ge[n], sizeof(g_ge[0]), "%s", p);
	}
	if (p)
		snprintf(g_ge_rest, sizeof(g_ge_rest), ",%s", p);
	for (const char *c = g_ge_rest; *c; ++c)
		fields += *c == ',';
	if (n < GF_N || fields > 11)
		g_ge_long = 1;
}

static void ge_rule(char *out, size_t size)
{
	snprintf(out, size, "%s,%s,%s,%s,%s,%s,%s,%s%s", g_ge[GF_ON],
		 g_ge[GF_TARGET], g_ge[GF_C1], g_ge[GF_A1], g_ge[GF_C2],
		 g_ge[GF_A2], g_ge[GF_KIND], g_ge[GF_NAME], g_ge_rest);
}

/*
 * How a condition takes its value, from the catalog: n none, r a number
 * from lo to hi, e a status effect, j an ability
 */
static char ge_arg_kind(const char *cond, int *lo, int *hi)
{
	const char *e = gc_find('c', cond);

	if (e)
		e = strchr(e, ':');
	*lo = 0;
	*hi = strncmp(cond, "TP_", 3) ? 100 : 3000;
	if (!cond[0])
		return 'n';
	if (e) {
		if (e[1] == 'r')
			sscanf(e, ":r:%d:%d", lo, hi);
		return e[1];
	}
	if (!strcmp(cond, "STATUS") || !strcmp(cond, "NOT_STATUS"))
		return 'e';
	if (!strncmp(cond, "JA_", 3))
		return 'j';
	for (size_t k = 0; k < ARRAY_SIZE(g_gs_conds); ++k)
		if (!strcmp(g_gs_conds[k][0], cond))
			return g_gs_conds[k][2] ? 'r' : 'n';
	return '?';
}

static void ge_target_text(char *out, size_t size, const char *target)
{
	for (size_t k = 0; k < ARRAY_SIZE(g_gs_targets); ++k)
		if (!strcmp(g_gs_targets[k][0], target)) {
			snprintf(out, size, "%s", g_gs_targets[k][1]);
			return;
		}
	gs_pretty(out, size, target);
}

static void ge_cond_text(char *out, size_t size, const char *cond,
			 const char *arg)
{
	char c[40];

	if (!cond[0] || !strcmp(cond, "-")) {
		snprintf(out, size, "-");
		return;
	}
	snprintf(c, sizeof(c), "%s", cond);
	gs_cond_text(out, size, c, arg);
}

static const char *ge_kind_text(const char *kind)
{
	for (size_t k = 0; k < ARRAY_SIZE(g_ge_kinds); ++k)
		if (!strcmp(g_ge_kinds[k][0], kind))
			return g_ge_kinds[k][1];
	return kind[0] ? kind : "-";
}

static int xgedit_rows(void)
{
	return GE_ROWS + (g_gs_said[0] ? 1 : 0);
}

static void xgedit_row(int k, struct row *r)
{
	static const char *const what[] = { "Target",
					    "If",
					    "And",
					    "Do",
					    "What",
					    "Done",
					    "Delete this gambit" };
	char t[48];
	int lo, hi, c = k == GE_IF ? GF_C1 : GF_C2;

	if (k >= GE_ROWS) {
		snprintf(r->left, sizeof(r->left), "%s", g_gs_said);
		r->colour = UI_GREY;
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s", what[k]);
	switch (k) {
	case GE_TARGET:
		ge_target_text(t, sizeof(t), g_ge[GF_TARGET]);
		xv_value(r, t);
		break;
	case GE_IF:
	case GE_AND:
		ge_cond_text(t, sizeof(t), g_ge[c], g_ge[c + 1]);
		if (ge_arg_kind(g_ge[c], &lo, &hi) == 'r')
			xv_value(r, t);
		else
			snprintf(r->right, sizeof(r->right), "%.28s", t);
		break;
	case GE_DO:
		xv_value(r, ge_kind_text(g_ge[GF_KIND]));
		break;
	case GE_WHAT:
		if (ge_named(g_ge[GF_KIND]) && g_ge[GF_NAME][0])
			gs_pretty(r->right, sizeof(r->right), g_ge[GF_NAME]);
		else
			snprintf(r->right, sizeof(r->right), "-");
		if (!ge_named(g_ge[GF_KIND]))
			r->colour = UI_GREY;
		break;
	case GE_DONE:
		r->colour = UI_GOLD;
		break;
	default:
		break;
	}
	if (g_ge_long && k != GE_DELETE)
		r->colour = UI_GREY;
}

/*
 * The list a part of the rule is picked from: catalog entries, or this
 * file's own words where the catalog has none
 */
#define PK_MAX 320
enum { PK_TARGET, PK_IF, PK_AND, PK_ARG1, PK_ARG2, PK_DO, PK_WHAT };
static const char *g_pk[PK_MAX];
static u8 g_pk_dim[PK_MAX]; /* a spell it may not have learned */
static int g_npk, g_pk_field;

static void pk_add(const char *item, int dim)
{
	if (g_npk >= PK_MAX)
		return;
	g_pk_dim[g_npk] = (u8)dim;
	g_pk[g_npk++] = item;
}

static void pk_catalog(char kind, int dim)
{
	for (int k = 0; k < g_ngc; ++k)
		if (g_gc_kind[k] == kind)
			pk_add(gc_entry(k), dim);
}

static int gs_cond_named(const char *entry)
{
	size_t len = strcspn(entry, ":");

	for (size_t k = 0; k < ARRAY_SIZE(g_gs_conds); ++k)
		if (strlen(g_gs_conds[k][0]) == len &&
		    !strncmp(g_gs_conds[k][0], entry, len))
			return 1;
	return 0;
}

static void pk_fill(void)
{
	const char *kind = g_ge[GF_KIND], *e;
	int lo, hi, c = g_pk_field == PK_ARG1 ? GF_C1 : GF_C2;

	g_npk = 0;
	switch (g_pk_field) {
	case PK_TARGET:
		pk_catalog('t', 0);
		for (size_t k = 0; !g_npk && k < 11; ++k)
			pk_add(g_gs_targets[k][0], 0);
		break;
	case PK_AND:
		pk_add("-", 0);
		/* fall through */
	case PK_IF:
		/* the conditions this file has words for first */
		for (size_t k = 0; k < ARRAY_SIZE(g_gs_conds); ++k) {
			e = gc_find('c', g_gs_conds[k][0]);
			if (e || !g_ngc)
				pk_add(e ? e : g_gs_conds[k][0], 0);
		}
		for (int k = 0; k < g_ngc; ++k)
			if (g_gc_kind[k] == 'c' && !gs_cond_named(gc_entry(k)))
				pk_add(gc_entry(k), 0);
		break;
	case PK_ARG1:
	case PK_ARG2:
		if (ge_arg_kind(g_ge[c], &lo, &hi) == 'j')
			pk_catalog('j', 0);
		else
			for (size_t k = 0; k < ARRAY_SIZE(g_ge_effects); ++k)
				pk_add(g_ge_effects[k], 0);
		break;
	case PK_DO:
		for (size_t k = 0; k < ARRAY_SIZE(g_ge_kinds); ++k)
			pk_add(g_ge_kinds[k][0], 0);
		break;
	default:
		if (kind[0] == 'w')
			pk_add("BEST", 0);
		pk_catalog(kind[0], 0);
		if (kind[0] == 's')
			pk_catalog('u', 1);
		break;
	}
}

static const char *pk_title(void)
{
	static const char *const title[] = { "Target", "If",	"And",
					     "Value",  "Value", "Do" };
	int lo, hi, c = g_pk_field == PK_ARG1 ? GF_C1 : GF_C2;

	if (g_pk_field == PK_ARG1 || g_pk_field == PK_ARG2)
		return ge_arg_kind(g_ge[c], &lo, &hi) == 'j' ? "Ability" :
							       "Status effect";
	if (g_pk_field != PK_WHAT)
		return title[g_pk_field];
	return ge_kind_text(g_ge[GF_KIND]);
}

/* the list, then what the server last said about it */
static int xgpick_rows(void)
{
	return g_npk + (g_gs_said[0] ? 1 : 0);
}

static void xgpick_row(int k, struct row *r)
{
	const char *e, *colon;
	char name[40], ak;

	if (k >= g_npk) {
		snprintf(r->left, sizeof(r->left), "%s", g_gs_said);
		r->colour = UI_GREY;
		return;
	}
	e = g_pk[k];
	colon = strchr(e, ':');
	ak = colon ? colon[1] : 'n';
	snprintf(name, sizeof(name), "%.*s", (int)strcspn(e, ":"), e);
	switch (g_pk_field) {
	case PK_TARGET:
		ge_target_text(r->left, sizeof(r->left), name);
		break;
	case PK_IF:
	case PK_AND:
		if (!strcmp(name, "-"))
			snprintf(r->left, sizeof(r->left), "(none)");
		else
			ge_cond_text(r->left, sizeof(r->left), name,
				     ak == 'r' ? "n" :
				     ak == 'n' ? "" :
						 "...");
		break;
	case PK_DO:
		snprintf(r->left, sizeof(r->left), "%s", ge_kind_text(name));
		break;
	default:
		gs_pretty(r->left, sizeof(r->left), name);
		if (colon && isdigit((u8)colon[1]))
			snprintf(r->right, sizeof(r->right), "Lv%d%s",
				 atoi(colon + 1),
				 colon[strlen(colon) - 1] == 's' ? " sub" : "");
		break;
	}
	r->colour = g_pk_dim[k] ? UI_GREY : UI_WHITE;
}

static int xifo_rows(void)
{
	switch (g_main) {
	case MAIN_XSQUAD:
		return g_npm + XS_ROWS;
	case MAIN_XMATE:
		return XM_ROWS;
	case MAIN_XCAMP:
		return XC_ROWS;
	case MAIN_XHELP:
		return (int)ARRAY_SIZE(g_help_topic);
	case MAIN_XCOOP:
		return xcoop_rows();
	case MAIN_XQR:
		return 0;
	case MAIN_XGSETS:
		return xgsets_rows();
	case MAIN_XGRULES:
		return xgrules_rows();
	case MAIN_XGEDIT:
		return xgedit_rows();
	case MAIN_XGPICK:
		return xgpick_rows();
	default:
		return g_nxt;
	}
}

static const char *xmate_keys(void)
{
	if (g_gs_said[0])
		return g_gs_said;
	switch (g_main_at) {
	case XM_PROLE:
	case XM_RANGE:
	case XM_AA:
	case XM_REST:
		return "Left/Right: change  B: back";
	case XM_JOB:
	case XM_SUB:
	case XM_LOCK:
		return "Left/Right: change  A: send  B: back";
	case XM_GAMBITS:
		return "A: open  B: back";
	default:
		return "A: choose  B: back";
	}
}

static void page_xifo(void)
{
	char corner[16], title[32];
	int out = 0;

	if (g_main == MAIN_XSQUAD) {
		for (int k = 0; k < g_npm; ++k)
			out += g_pm[k].out;
		snprintf(corner, sizeof(corner), "%d of %d out", out, g_npm);
		page_list("Squad", corner, g_npm + XS_ROWS, g_main_at,
			  g_main_top, xsquad_row, "",
			  g_main_at - g_npm >= XS_FOLLOW ?
				  "Left/Right: change  Y: refresh  B: back" :
				  "A: open  Y: refresh  B: back");
	} else if (g_main == MAIN_XMATE) {
		snprintf(corner, sizeof(corner), "%s%d",
			 job_name((u8)g_pmate.mjob), g_pmate.level);
		page_list(g_pmate.name, corner, XM_ROWS, g_main_at, g_main_top,
			  xmate_row, "", xmate_keys());
	} else if (g_main == MAIN_XGSETS) {
		snprintf(corner, sizeof(corner), "%s",
			 job_name((u8)g_pmate.mjob));
		page_list("Gambits", corner, xgsets_rows(), g_main_at,
			  g_main_top, xgsets_row, "",
			  "A: open  Y: use  B: back");
	} else if (g_main == MAIN_XGRULES) {
		snprintf(corner, sizeof(corner), "%s%s", g_gr_job,
			 strchr(g_gr_flags, 'o') ? "" : " copy");
		page_list(g_gr_name[0] ? g_gr_name : "Gambits", corner,
			  xgrules_rows(), g_main_at, g_main_top, xgrules_row,
			  "Asking the server...",
			  g_gr_held >= 0 ? "Up/Down: move  Y: put down" :
			  g_gr_warned	 ? "Not saved: B again to leave" :
			  g_main_at < g_ngr ?
					"A: edit  Left/Right: off/on  Y: move" :
					"A: choose  B: back");
	} else if (g_main == MAIN_XGEDIT) {
		snprintf(title, sizeof(title), "%s %d",
			 g_ge_index < g_ngr ? "Gambit" : "New gambit",
			 g_ge_index + 1);
		page_list(title, g_gr_job, xgedit_rows(), g_main_at, g_main_top,
			  xgedit_row, "",
			  g_ge_long ? "Only the PC edits this rule  B: back" :
				      "A: choose  Left/Right: change  B: back");
	} else if (g_main == MAIN_XGPICK) {
		snprintf(corner, sizeof(corner), "%d", g_npk);
		page_list(pk_title(), corner, xgpick_rows(), g_main_at,
			  g_main_top, xgpick_row, "Asking the server...",
			  "A: pick  B: back");
	} else if (g_main == MAIN_XCAMP) {
		page_list("Camp", "", XC_ROWS, g_main_at, g_main_top, xcamp_row,
			  "", "Left/Right: change  A: send  B: back");
	} else if (g_main == MAIN_XHELP) {
		page_list("Help", "", ARRAY_SIZE(g_help_topic), g_main_at,
			  g_main_top, xhelp_row, "",
			  "A: read  B: back  X: close");
	} else if (g_main == MAIN_XCOOP) {
		page_list("Co-op", g_co_world, xcoop_rows(), g_main_at,
			  g_main_top, xcoop_row, "",
			  g_main_at >= CO_ROWS ?
				  "A twice: kick  Y: refresh" :
			  g_main_at == CO_JOIN ?
				  "A: type  Y: scan  B: back" :
				  "A: choose  Y: refresh  B: back");
	} else if (g_main == MAIN_XQR) {
		page_xqr();
	} else {
		page_list(g_help_title, "", g_nxt, g_main_at, g_main_top,
			  xtext_row, "Asking the server...",
			  "Up/Down: scroll  B: back  X: close");
	}
}

static void xcamp_pad(u32 down)
{
	char want[48];
	int step = down & KEY_DLEFT ? -1 : 1;

	if (down & (KEY_DLEFT | KEY_DRIGHT)) {
		if (g_main_at == XC_PULLER)
			g_xc_puller =
				(g_xc_puller + step + g_npm + 1) % (g_npm + 1);
		else if (g_main_at == XC_RANGE)
			g_xc_range = g_xc_range + step * 5 < CAMP_RANGE_MIN ?
					     CAMP_RANGE_MIN :
				     g_xc_range + step * 5 > CAMP_RANGE_MAX ?
					     CAMP_RANGE_MAX :
					     g_xc_range + step * 5;
		return;
	}
	if (!(down & KEY_A))
		return;
	switch (g_main_at) {
	case XC_STATE:
		xq_send("!squad panel");
		break;
	case XC_SET:
		xq_command("!squad camp");
		break;
	case XC_START:
		xq_command("!squad camp start");
		break;
	case XC_PAUSE:
		xq_command("!squad camp %s",
			   g_camp_paused ? "resume" : "pause");
		break;
	case XC_OFF:
		xq_command("!squad camp off");
		break;
	case XC_PULLER:
		if (g_xc_puller)
			xq_command("!squad pull %d",
				   g_pm[g_xc_puller - 1].slot);
		else
			xq_command("!squad pull me");
		break;
	case XC_RANGE:
		xq_command("!squad camp range %d", g_xc_range);
		break;
	case XC_REST:
		xq_command("!squad camp rest %s", g_camp_rest ? "off" : "on");
		break;
	default:
		want[0] = 0;
		if (!type_text("A monster's name, or any", want, sizeof(want)))
			break;
		/* the command takes a name with _ for its spaces */
		for (char *p = want; *p; ++p)
			if (*p == ' ')
				*p = '_';
		xq_command("!squad camp want %s", want[0] ? want : "any");
		break;
	}
}

/* the mate open, as the panel last said it */
static void xmate_again(void)
{
	for (int k = 0; k < g_npm; ++k)
		if (g_pm[k].slot == g_pmate.slot)
			g_pmate.out = g_pm[k].out;
}

static void xmate_send(int row)
{
	struct mate *m = &g_pmate;

	switch (row) {
	case XM_PROLE:
		if (m->prole >= 0 && m->prole <= 5) {
			g_gsq_role = gsq_next();
			xq_send("!gsq prs %d %d %d", g_gsq_role, m->slot,
				m->prole);
		}
		break;
	case XM_RANGE:
		if (g_xm_range < 0)
			break;
		xq_send("!squad range %d %s", m->slot, g_xm_ranges[g_xm_range]);
		/* a mate that is out takes its distance when called again */
		if (m->out)
			xq_send("!squad reapply %d", m->slot);
		break;
	case XM_AA:
		if (g_xm_aa >= 0)
			xq_send("!squad autoattack %d %s", m->slot,
				g_xm_aas[g_xm_aa]);
		break;
	case XM_REST:
		if (g_xm_rest == 0)
			xq_send("!squad restfight %d off", m->slot);
		else if (g_xm_rest > 0)
			xq_send("!squad restfight %d %d", m->slot,
				g_xm_rest * 10);
		break;
	case XM_JOB:
		g_gc_slot = -1;
		xq_command("!squad job %d %s", m->slot, job_name((u8)m->mjob));
		break;
	case XM_SUB:
		g_gc_slot = -1;
		xq_command("!squad sub %d %s", m->slot,
			   m->sjob ? job_name((u8)m->sjob) : "none");
		break;
	case XM_LOCK:
		xq_ask(m->name, MAIN_XMATE, "!squad gearlock %d all %s",
		       m->slot, g_xm_lock ? "on" : "off");
		break;
	default:
		break;
	}
}

static void xsquad_send(int row)
{
	switch (row) {
	case XS_FOLLOW:
		if (g_xs_follow >= 0)
			xq_command("!squad follow %s",
				   g_xs_follows[g_xs_follow]);
		break;
	case XS_ENGAGE:
		if (g_xs_engage >= 0)
			xq_command("!squad engage %s",
				   g_xs_engages[g_xs_engage]);
		break;
	case XS_AUTO:
		if (g_xs_auto >= 0)
			xq_command("!squad autoequip %s",
				   g_xs_auto ? "on" : "off");
		break;
	default:
		break;
	}
}

/*
 * A value changed with Left/Right goes to the server once the buttons
 * rest, so stepping through a list sends one command, not one a step
 */
static void xv_flush(void)
{
	int page = g_xv_page;

	g_xv_page = 0;
	if (page == MAIN_XMATE)
		xmate_send(g_xv_row);
	else if (page == MAIN_XSQUAD)
		xsquad_send(g_xv_row);
}

static void xv_later(int row)
{
	if (g_xv_page && (g_xv_page != g_main || g_xv_row != row))
		xv_flush();
	g_xv_page = g_main;
	g_xv_row = row;
	g_xv_at = osGetTime();
}

static void xmate_pad(u32 down)
{
	struct mate *m = &g_pmate;
	char item[40];
	int step = down & KEY_DLEFT ? -1 : 1;

	if (down & (KEY_DLEFT | KEY_DRIGHT)) {
		switch (g_main_at) {
		case XM_PROLE:
			m->prole = m->prole < 0 || m->prole > 5 ?
					   0 :
					   (m->prole + step + 6) % 6;
			xv_later(g_main_at);
			break;
		case XM_RANGE:
			g_xm_range = g_xm_range < 0 ?
					     0 :
					     (g_xm_range + step + 7) % 7;
			xv_later(g_main_at);
			break;
		case XM_AA:
			g_xm_aa = g_xm_aa < 0 ? 0 : (g_xm_aa + step + 3) % 3;
			xv_later(g_main_at);
			break;
		case XM_REST:
			g_xm_rest = g_xm_rest < 0 ?
					    0 :
					    (g_xm_rest + step + 10) % 10;
			xv_later(g_main_at);
			break;
		/* a job change or the lock waits for A */
		case XM_JOB:
			m->mjob = (m->mjob - 1 + 18 + step) % 18 + 1;
			break;
		case XM_SUB:
			m->sjob = (m->sjob + 19 + step) % 19;
			break;
		case XM_LOCK:
			g_xm_lock = !g_xm_lock;
			break;
		default:
			break;
		}
		return;
	}
	if (!(down & KEY_A))
		return;
	switch (g_main_at) {
	case XM_CALL:
		xq_command("!squad %s %d", m->out ? "dismiss" : "call",
			   m->slot);
		break;
	case XM_GAMBITS:
		page_leave();
		page_enter(MAIN_XGSETS);
		g_main_at = g_main_top = 0;
		gs_ask_list();
		break;
	case XM_GEAR:
		xq_ask(m->name, MAIN_XMATE, "!squad gear %d", m->slot);
		break;
	case XM_EQUIP:
		item[0] = 0;
		if (type_text("An item's name", item, sizeof(item)) && item[0])
			xq_ask(m->name, MAIN_XMATE, "!squad equip %d %s",
			       m->slot, item);
		break;
	case XM_UNEQUIP:
		xq_ask(m->name, MAIN_XMATE, "!squad unequip %d all", m->slot);
		break;
	default:
		if (g_xv_page == MAIN_XMATE && g_xv_row == g_main_at)
			g_xv_page = 0;
		xmate_send(g_main_at);
		break;
	}
}

static void xsquad_pad(u32 down)
{
	char item[40];
	int row = g_main_at - g_npm;
	int step = down & KEY_DLEFT ? -1 : 1;

	if (down & KEY_Y) {
		xv_flush();
		xq_send("!squad panel");
		return;
	}
	if (down & (KEY_DLEFT | KEY_DRIGHT | KEY_A) && row >= XS_FOLLOW) {
		if (row == XS_FOLLOW)
			g_xs_follow = g_xs_follow < 0 ?
					      0 :
					      (g_xs_follow + step + 3) % 3;
		else if (row == XS_ENGAGE)
			g_xs_engage = g_xs_engage < 1;
		else
			g_xs_auto = !(g_xs_auto < 0 ? g_auto_equip : g_xs_auto);
		xv_later(row);
		if (down & KEY_A)
			xv_flush();
		return;
	}
	if (!(down & KEY_A))
		return;
	if (g_main_at < g_npm) {
		xv_flush();
		g_pmate = g_pm[g_main_at];
		g_pmate.set = 0;
		g_pmate.prole = -1;
		g_xm_range = g_xm_aa = g_xm_rest = -1;
		page_leave();
		page_enter(MAIN_XMATE);
		g_main_at = g_main_top = 0;
		/* its set, its role, and the sets' names */
		gs_ask_mates();
		gs_ask_roles();
		gs_ask_list();
	} else if (row == XS_CALL) {
		xq_command("!squad call all");
	} else if (row == XS_DISMISS) {
		xq_command("!squad dismiss");
	} else if (row == XS_GIVE) {
		item[0] = 0;
		if (type_text("An item from your bags", item, sizeof(item)) &&
		    item[0])
			xq_ask("Give an item", MAIN_XSQUAD, "!squad give %s",
			       item);
	}
}

/* the open mate runs set num from now on, 0 for its job's rules */
static void gs_use(int num)
{
	if (num > 0)
		xq_send("!squad ruleset %d %d", g_pmate.slot, num);
	else
		xq_send("!squad ruleset %d off", g_pmate.slot);
	if (g_pmate.out)
		xq_send("!squad reapply %d", g_pmate.slot);
	gs_ask_mates();
}

/* a set of ours with no rules yet, for the open mate's job */
static void gs_new(void)
{
	char name[25] = "";

	if (!type_text("The new set's name", name, sizeof(name)) || !name[0])
		return;
	page_leave();
	page_enter(MAIN_XGRULES);
	g_main_at = g_main_top = 0;
	g_ngr = g_gr_num = g_gr_warned = 0;
	g_gr_dirty = 1;
	g_gr_held = -1;
	g_gs_said[0] = 0;
	snprintf(g_gr_name, sizeof(g_gr_name), "%s", name);
	snprintf(g_gr_rev, sizeof(g_gr_rev), "-");
	snprintf(g_gr_flags, sizeof(g_gr_flags), "o");
	snprintf(g_gr_job, sizeof(g_gr_job), "%s", job_name((u8)g_pmate.mjob));
	gs_ask_catalog();
}

static void xgsets_pad(u32 down)
{
	const struct gs_set *s = &g_gs[g_main_at - 1];

	if (g_main_at == g_ngs + 1 && down & KEY_A) {
		gs_new();
		return;
	}
	if (g_main_at > g_ngs)
		return;
	if (down & KEY_Y)
		gs_use(g_main_at ? s->num : 0);
	if (!(down & KEY_A))
		return;
	if (!g_main_at) {
		gs_use(0);
		return;
	}
	page_leave();
	page_enter(MAIN_XGRULES);
	g_main_at = g_main_top = 0;
	gs_ask_set(s->num);
	gs_ask_catalog();
}

/*
 * Save the set. One of ours goes back over itself; any other is saved as
 * a new set of ours under a name typed here.
 */
static void gs_save(void)
{
	char name[25];
	int mine = strchr(g_gr_flags, 'o') != NULL, ok;

	if (g_gs_parts)
		return;
	for (int k = 0; k < g_ngr; ++k)
		if (g_gr[k][0] == '?') {
			snprintf(g_gs_said, sizeof(g_gs_said),
				 "It has rules only the PC can save.");
			return;
		}
	snprintf(name, sizeof(name), "%s", g_gr_name);
	if (!mine && !type_text("The new set's name", name, sizeof(name)))
		return;
	/* the server takes letters, digits, - and _ for a space */
	for (char *p = name; *p; ++p)
		if (!isalnum((u8)*p) && *p != '-')
			*p = '_';
	if (!name[0])
		return;
	ok = mine && g_gr_num ? gs_pack(g_gr_num, g_gr_rev, name) :
				gs_pack(0, "-", name);
	snprintf(g_gs_said, sizeof(g_gs_said), "%s",
		 ok ? "Saving..." : "The set is too long to send.");
}

static void xgedit_open(int index, int chain);

/* after list_move: a held rule goes one row up or down with the cursor */
static void xgrules_pad(u32 down)
{
	char *rule = g_main_at < g_ngr ? g_gr[g_main_at] : NULL;

	if (g_gr_held >= 0 && down & (KEY_DUP | KEY_DDOWN | KEY_L | KEY_R)) {
		char held[GS_RULE];
		int from = g_gr_held;
		int to = from + (down & KEY_DUP	  ? -1 :
				 down & KEY_DDOWN ? 1 :
						    0);

		if (to >= 0 && to < g_ngr && to != from) {
			memcpy(held, g_gr[from], sizeof(held));
			memcpy(g_gr[from], g_gr[to], sizeof(held));
			memcpy(g_gr[to], held, sizeof(held));
			g_gr_held = to;
			g_gr_dirty = 1;
		}
		g_main_at = g_gr_held;
		list_move(0, xgrules_rows(), PAGE_ROWS, &g_main_at,
			  &g_main_top);
		return;
	}
	if (down & KEY_Y && g_main_at < g_ngr) {
		g_gr_held = g_gr_held >= 0 ? -1 : g_main_at;
		return;
	}
	if (down & (KEY_DLEFT | KEY_DRIGHT) && g_main_at < g_ngr) {
		if (rule[0] == '0' || rule[0] == '1') {
			rule[0] = down & KEY_DLEFT ? '0' : '1';
			g_gr_dirty = 1;
		}
		return;
	}
	if (!(down & KEY_A))
		return;
	g_gr_held = -1;
	g_gs_said[0] = 0;
	if (g_main_at < g_ngr) {
		if (rule[0] == '?')
			snprintf(g_gs_said, sizeof(g_gs_said),
				 "Only the PC can change this rule.");
		else
			xgedit_open(g_main_at, 0);
	} else if (g_main_at - g_ngr == XG_ADD) {
		if (g_ngr >= GS_MAX)
			snprintf(g_gs_said, sizeof(g_gs_said),
				 "A set holds %d gambits at most.", GS_MAX);
		else
			xgedit_open(g_ngr, 1);
	} else if (g_main_at - g_ngr == XG_USE) {
		if (g_gr_dirty || !g_gr_num)
			snprintf(g_gs_said, sizeof(g_gs_said),
				 "Save the set first.");
		else
			gs_use(g_gr_num);
	} else if (g_main_at - g_ngr == XG_SAVE && g_gr_dirty) {
		gs_save();
	}
}

static void pk_open(int field);

/* a new rule walks through the lists one after another */
static void xgedit_open(int index, int chain)
{
	ge_open(index);
	g_ge_chain = chain;
	page_leave();
	page_enter(MAIN_XGEDIT);
	g_main_at = g_main_top = 0;
	if (chain)
		pk_open(PK_TARGET);
}

/* a number for condition c, typed; 0 when the keyboard was shut */
static int ge_ask_number(int c)
{
	char text[12];
	int lo, hi, v;

	ge_arg_kind(g_ge[c], &lo, &hi);
	snprintf(text, sizeof(text), "%s", g_ge[c + 1]);
	snprintf(g_gs_said, sizeof(g_gs_said), "From %d to %d", lo, hi);
	if (!type_text(g_gs_said, text, sizeof(text))) {
		g_gs_said[0] = 0;
		return 0;
	}
	g_gs_said[0] = 0;
	if (!isdigit((u8)text[text[0] == '-']))
		return 0;
	v = atoi(text);
	v = v < lo ? lo : v > hi ? hi : v;
	snprintf(g_ge[c + 1], sizeof(g_ge[0]), "%d", v);
	return 1;
}

/* the rule as it stands, checked, back into the set */
static void ge_done(void)
{
	char rule[GS_RULE];
	int lo, hi;
	const char *bad = NULL;

	for (int c = GF_C1; c <= GF_C2; c += 2) {
		char ak = ge_arg_kind(g_ge[c], &lo, &hi);

		if (c == GF_C2 && !g_ge[c][0])
			continue;
		if (!g_ge[c][0])
			bad = "Pick a condition.";
		else if (ak != 'n' && ak != '?' && !g_ge[c + 1][0])
			bad = "The condition needs a value.";
	}
	if (!bad && !g_ge[GF_KIND][0])
		bad = "Pick what to do.";
	else if (!bad && ge_named(g_ge[GF_KIND]) && !g_ge[GF_NAME][0])
		bad = "Pick what to use.";
	else if (!bad && g_ge_index >= g_ngr && g_ngr >= GS_MAX)
		bad = "The set is full.";
	if (bad) {
		snprintf(g_gs_said, sizeof(g_gs_said), "%s", bad);
		return;
	}
	if (!ge_named(g_ge[GF_KIND]))
		g_ge[GF_NAME][0] = 0;
	ge_rule(rule, sizeof(rule));
	snprintf(g_gr[g_ge_index], sizeof(g_gr[0]), "%s", rule);
	if (g_ge_index >= g_ngr)
		g_ngr = g_ge_index + 1;
	g_gr_dirty = 1;
	page_leave();
	page_enter(MAIN_XGRULES);
	g_main_at = g_ge_index;
	list_move(0, xgrules_rows(), PAGE_ROWS, &g_main_at, &g_main_top);
}

static void ge_delete(void)
{
	if (g_ge_index < g_ngr) {
		memmove(g_gr[g_ge_index], g_gr[g_ge_index + 1],
			(size_t)(g_ngr - g_ge_index - 1) * sizeof(g_gr[0]));
		--g_ngr;
		g_gr_dirty = 1;
	}
	page_leave();
	page_enter(MAIN_XGRULES);
	g_main_at = g_ge_index < g_ngr ? g_ge_index : g_ngr;
	list_move(0, xgrules_rows(), PAGE_ROWS, &g_main_at, &g_main_top);
}

static int ge_cycle(const char *const *list, size_t n, size_t stride,
		    char *field, int step)
{
	size_t k = 0;

	while (k < n && strcmp(list[k * stride], field))
		++k;
	k = k >= n ? 0 : (k + n + (size_t)step) % n;
	snprintf(field, sizeof(g_ge[0]), "%s", list[k * stride]);
	return 1;
}

static void xgedit_pad(u32 down)
{
	int step = down & KEY_DLEFT ? -1 : 1, lo, hi, v;
	int c = g_main_at == GE_IF ? GF_C1 : GF_C2;

	if (g_ge_long) {
		if (down & KEY_A && g_main_at == GE_DELETE)
			ge_delete();
		return;
	}
	if (down & (KEY_DLEFT | KEY_DRIGHT)) {
		g_gs_said[0] = 0;
		switch (g_main_at) {
		case GE_TARGET:
			ge_cycle(&g_gs_targets[0][0], 11, 2, g_ge[GF_TARGET],
				 step);
			break;
		case GE_DO:
			ge_cycle(&g_ge_kinds[0][0], ARRAY_SIZE(g_ge_kinds), 2,
				 g_ge[GF_KIND], step);
			g_ge[GF_NAME][0] = 0;
			break;
		case GE_IF:
		case GE_AND:
			if (ge_arg_kind(g_ge[c], &lo, &hi) != 'r')
				break;
			v = atoi(g_ge[c + 1]);
			v += step * (hi > 1000 ? 100 : hi > 200 ? 50 : 5);
			v = v < lo ? lo : v > hi ? hi : v;
			snprintf(g_ge[c + 1], sizeof(g_ge[0]), "%d", v);
			break;
		default:
			break;
		}
		return;
	}
	if (!(down & KEY_A))
		return;
	g_gs_said[0] = 0;
	switch (g_main_at) {
	case GE_TARGET:
		pk_open(PK_TARGET);
		break;
	case GE_IF:
		pk_open(PK_IF);
		break;
	case GE_AND:
		pk_open(PK_AND);
		break;
	case GE_DO:
		pk_open(PK_DO);
		break;
	case GE_WHAT:
		if (!ge_named(g_ge[GF_KIND])) {
			snprintf(g_gs_said, sizeof(g_gs_said),
				 "This action uses nothing named.");
			break;
		}
		if (g_ge[GF_KIND][0] == 'w' && !g_pmate.out)
			snprintf(g_gs_said, sizeof(g_gs_said),
				 "Call %s to list its weapon skills.",
				 g_pmate.name);
		if (g_ge[GF_KIND][0] == 'w')
			gs_ask_ws();
		pk_open(PK_WHAT);
		break;
	case GE_DONE:
		ge_done();
		break;
	case GE_DELETE:
		ge_delete();
		break;
	default:
		break;
	}
}

/* the list for a part of the rule, on the part's value if it has one */
static void pk_open(int field)
{
	static const int gf[] = { GF_TARGET, GF_C1,   GF_C2,  GF_A1,
				  GF_A2,     GF_KIND, GF_NAME };
	const char *now = g_ge[gf[field]];
	size_t len;

	g_pk_field = field;
	pk_fill();
	page_leave();
	page_enter(MAIN_XGPICK);
	g_main_at = g_main_top = 0;
	if (field == PK_AND && !now[0])
		return;
	for (int k = 0; k < g_npk; ++k) {
		len = strcspn(g_pk[k], ":");
		if (strlen(now) == len && !strncmp(g_pk[k], now, len)) {
			g_main_at = k;
			break;
		}
	}
	list_move(0, xgpick_rows(), PAGE_ROWS, &g_main_at, &g_main_top);
}

/* back to the editor, on row at */
static void pk_back(int at)
{
	page_leave();
	page_enter(MAIN_XGEDIT);
	g_main_at = at;
	list_move(0, xgedit_rows(), PAGE_ROWS, &g_main_at, &g_main_top);
}

/* a condition picked: its value next, typed or from a list */
static void pk_cond(int c)
{
	int lo, hi;
	char ak = ge_arg_kind(g_ge[c], &lo, &hi);

	g_ge[c + 1][0] = 0;
	if (ak == 'r') {
		snprintf(g_ge[c + 1], sizeof(g_ge[0]), "%d", lo);
		ge_ask_number(c);
	} else if (ak == 'e' || ak == 'j') {
		pk_open(c == GF_C1 ? PK_ARG1 : PK_ARG2);
		return;
	}
	if (g_ge_chain && c == GF_C1)
		pk_open(PK_DO);
	else
		pk_back(c == GF_C1 ? GE_IF : GE_AND);
}

static void pk_pick(void)
{
	char name[40];

	if (g_main_at >= g_npk)
		return;
	snprintf(name, sizeof(name), "%.*s", (int)strcspn(g_pk[g_main_at], ":"),
		 g_pk[g_main_at]);
	switch (g_pk_field) {
	case PK_TARGET:
		snprintf(g_ge[GF_TARGET], sizeof(g_ge[0]), "%s", name);
		if (g_ge_chain)
			pk_open(PK_IF);
		else
			pk_back(GE_TARGET);
		break;
	case PK_IF:
	case PK_AND:
		if (!strcmp(name, "-")) {
			g_ge[GF_C2][0] = g_ge[GF_A2][0] = 0;
			pk_back(GE_AND);
			break;
		}
		snprintf(g_ge[g_pk_field == PK_IF ? GF_C1 : GF_C2],
			 sizeof(g_ge[0]), "%s", name);
		pk_cond(g_pk_field == PK_IF ? GF_C1 : GF_C2);
		break;
	case PK_ARG1:
	case PK_ARG2:
		snprintf(g_ge[g_pk_field == PK_ARG1 ? GF_A1 : GF_A2],
			 sizeof(g_ge[0]), "%s", name);
		if (g_ge_chain && g_pk_field == PK_ARG1)
			pk_open(PK_DO);
		else
			pk_back(g_pk_field == PK_ARG1 ? GE_IF : GE_AND);
		break;
	case PK_DO:
		if (strcmp(g_ge[GF_KIND], name))
			g_ge[GF_NAME][0] = 0;
		snprintf(g_ge[GF_KIND], sizeof(g_ge[0]), "%s", name);
		if (g_ge_chain && ge_named(name)) {
			if (name[0] == 'w')
				gs_ask_ws();
			pk_open(PK_WHAT);
		} else {
			g_ge_chain = 0;
			pk_back(ge_named(name) ? GE_WHAT : GE_DONE);
		}
		break;
	default:
		snprintf(g_ge[GF_NAME], sizeof(g_ge[0]), "%s", name);
		g_ge_chain = 0;
		pk_back(GE_DONE);
		break;
	}
}

/*
 * A Forever Offline page from its Main Menu button: Squad, Camp, Help or
 * Co-op, each asking the server for what it shows
 */
static void xifo_open(int page)
{
	page_leave();
	page_enter(page);
	if (page == MAIN_XCOOP && g_xifo_away) {
		g_co_hosting = g_co_closing = g_co_nv = 0;
		snprintf(
			g_co_said, sizeof(g_co_said),
			"At home only: log out, then Come home on the title menu.");
	} else if (page == MAIN_XCOOP) {
		co_ask("\"do\":\"host_status\"");
	} else if (page != MAIN_XHELP) {
		xq_send("!squad panel");
	}
	xifo_off_heading();
}

/* the mates' list may grow under the cursor and leave it on a heading */
static void xifo_off_heading(void)
{
	if (xifo_page(g_main) && xifo_heading(g_main_at))
		list_move(KEY_DDOWN, xifo_rows(), PAGE_ROWS, &g_main_at,
			  &g_main_top);
}

/* the Forever Offline pages' buttons, after list_move */
static void xifo_pad(u32 down)
{
	/* the cursor steps over headings, on in the way it went */
	if (xifo_heading(g_main_at))
		list_move(down & (KEY_DUP | KEY_L) ? KEY_DUP : KEY_DDOWN,
			  xifo_rows(), PAGE_ROWS, &g_main_at, &g_main_top);
	if (down & KEY_B) {
		xv_flush();
		/* changes not saved: a second B leaves them */
		if (g_main == MAIN_XGRULES && g_gr_dirty && !g_gr_warned) {
			g_gr_warned = 1;
			g_gr_held = -1;
			return;
		}
		/* the buttons' pages go back to their Main Menu page */
		if (g_main == MAIN_XSQUAD || g_main == MAIN_XCAMP ||
		    g_main == MAIN_XHELP || g_main == MAIN_XCOOP)
			g_cmd_page = 1;
		if (g_main == MAIN_XGPICK)
			g_ge_chain = 0;
		page_leave();
		page_enter(g_main == MAIN_XMATE	  ? MAIN_XSQUAD :
			   g_main == MAIN_XGSETS  ? MAIN_XMATE :
			   g_main == MAIN_XGRULES ? MAIN_XGSETS :
			   g_main == MAIN_XGEDIT  ? MAIN_XGRULES :
			   g_main == MAIN_XGPICK  ? MAIN_XGEDIT :
			   g_main == MAIN_XTEXT	  ? g_xt_back :
			   g_main == MAIN_XQR	  ? MAIN_XCOOP :
						    MAIN_TOP);
		g_gs_said[0] = 0;
		return;
	}
	switch (g_main) {
	case MAIN_XSQUAD:
		xsquad_pad(down);
		break;
	case MAIN_XMATE:
		xmate_pad(down);
		break;
	case MAIN_XGSETS:
		xgsets_pad(down);
		break;
	case MAIN_XGRULES:
		g_gr_warned = 0;
		xgrules_pad(down);
		break;
	case MAIN_XGEDIT:
		xgedit_pad(down);
		break;
	case MAIN_XGPICK:
		if (down & KEY_A)
			pk_pick();
		break;
	case MAIN_XCOOP:
		xcoop_pad(down);
		break;
	case MAIN_XCAMP:
		xcamp_pad(down);
		break;
	case MAIN_XQR:
		if (down & KEY_Y) {
			g_co_text = !g_co_text;
			show_main();
		}
		break;
	case MAIN_XHELP:
		if (down & KEY_A)
			xq_ask(g_help_topic[g_main_at][1], MAIN_XHELP,
			       "!help %s", g_help_topic[g_main_at][0]);
		break;
	default:
		break;
	}
}

static void show_main(void)
{
	static const char *const top[] = { "Status", "Items", "Equipment" };

	/* a page that shut the menu (a guide's map) leaves nothing to show */
	if (g_main == MAIN_SHUT)
		return;
	if (g_ui) {
		if (g_main == MAIN_TOP)
			show_cmds();
		else if (g_main == MAIN_STATUS)
			page_status();
		else if (g_main == MAIN_ITEMS)
			page_items();
		else if (g_main == MAIN_WORN)
			page_worn();
		else if (g_main == MAIN_SYNTH)
			page_synth();
		else if (g_main == MAIN_EMOTE)
			page_emote();
		else if (g_main == MAIN_CONFIG)
			page_config();
		else if (g_main == MAIN_PARTY)
			page_party();
		else if (g_main == MAIN_SCAN)
			page_scan();
		else if (g_main == MAIN_BAZAAR)
			page_bazaar();
		else if (g_main == MAIN_SETS)
			page_sets();
		else if (g_main == MAIN_SEA)
			page_sea();
		else if (g_main == MAIN_MOUNTS)
			page_mounts();
		else if (g_main == MAIN_BLACK)
			page_black();
		else if (pf_page(g_main))
			page_pf();
		else if (xifo_page(g_main))
			page_xifo();
		else if (hotbar_page(g_main))
			page_hotbar();
		else if (g_main >= MAIN_CHR_HOME)
			page_chr();
		else if (g_main >= MAIN_STATUS_MENU)
			page_stats();
		else if (g_main >= MAIN_QUESTS)
			page_logs();
		else
			page_pick();
		return;
	}
	ui_show(0);
	consoleSelect(g_text);
	consoleClear();
	if (g_main == MAIN_TOP) {
		printf("Main menu\n\n");
		for (int i = 0; i < 3; ++i)
			printf("%c %s\n", i == g_main_at ? '>' : ' ', top[i]);
	} else if (g_main == MAIN_STATUS) {
		main_status();
	} else if (g_main == MAIN_ITEMS) {
		main_items();
	} else {
		main_worn();
	}
	printf(g_main == MAIN_ITEMS ?
		       "\x1b[27;0HA: use  Y: on target  SELECT: sort" :
		       "\x1b[27;0HA: open  B: back  X: close");
	on_tab(TAB_DEBUG);
}

static void open_main(void)
{
	if (g_tab == TAB_MAP)
		set_tab(TAB_MAIN);
	g_menu = 0;
	g_cmd_page = 0;
	if (g_cmd > CMD_XIFO)
		g_cmd = CMD_XIFO;
	page_enter(MAIN_TOP);
	show_main();
}

static void shut_main(void)
{
	page_leave();
	g_main = MAIN_SHUT;
	g_emote_tab = 0;
	g_drop_slot = -1;
	set_tab(g_tab);
}

/* the Emote tab: the Emotes page, the tabs under it */
static void open_emotes(void)
{
	if (g_tab == TAB_MAP || g_tab == TAB_DEBUG)
		set_tab(g_last_tab == TAB_DEBUG ? TAB_MAIN : g_last_tab);
	g_menu = 0;
	page_enter(MAIN_EMOTE);
	g_emote_tab = 1;
	show_main();
}

/* the Config tab: our settings, the debug log among them */
static void open_config(void)
{
	if (g_tab == TAB_MAP || g_tab == TAB_DEBUG)
		set_tab(g_last_tab == TAB_DEBUG ? TAB_MAIN : g_last_tab);
	g_menu = 0;
	page_enter(MAIN_CONFIG);
	g_config_tab = 1;
	g_cfg_section = -1;
	show_main();
}

/* a button of the first page: its page, list or tab */
static void cmd_open(void)
{
	if (g_cmd == CMD_STATUS || g_cmd == CMD_ITEMS ||
	    g_cmd == CMD_EQUIPMENT) {
		page_leave();
		page_enter(g_cmd == CMD_STATUS ? MAIN_STATUS_MENU :
			   g_cmd == CMD_ITEMS  ? MAIN_ITEMS :
						 MAIN_WORN);
	} else if (g_cmd == CMD_MAGIC || g_cmd == CMD_ABILITIES) {
		shut_main();
		open_list(g_cmd == CMD_MAGIC);
	} else if ((g_cmd == CMD_QUESTS || g_cmd == CMD_MISSIONS) &&
		   chr_ready()) {
		g_chr_kind = g_cmd == CMD_QUESTS ? CHR_QUESTS : CHR_MISSIONS;
		chr_find_now();
		page_leave();
		page_enter(MAIN_CHR_HOME);
	} else if (g_cmd == CMD_QUESTS || g_cmd == CMD_MISSIONS) {
		page_leave();
		page_enter(g_cmd == CMD_QUESTS ? MAIN_QUESTS : MAIN_MISSIONS);
	} else if (g_cmd == CMD_KEY_ITEMS) {
		page_leave();
		key_item_rows();
		page_enter(MAIN_LOG);
		g_main_at = g_main_top = 0;
	} else if (g_cmd == CMD_REGION_INFO) {
		page_leave();
		page_enter(MAIN_REGIONS);
	} else if (g_cmd == CMD_CONFIG) {
		page_leave();
		page_enter(MAIN_CONFIG);
		g_cfg_section = -1;
	} else if (g_cmd == CMD_HOTBAR) {
		page_leave();
		page_enter(MAIN_HOTBAR);
	} else if (g_cmd == CMD_SYNTHESIS) {
		page_leave();
		page_enter(MAIN_SYNTH);
	} else if (g_cmd == CMD_EMOTES) {
		page_leave();
		page_enter(MAIN_EMOTE);
	} else if (g_cmd == CMD_TIME) {
		page_leave();
		time_text();
		page_enter(MAIN_INFO_TEXT);
	} else if (g_cmd == CMD_TRADE) {
		shut_main();
		main_trade();
	} else if (g_cmd == CMD_PARTY) {
		page_leave();
		page_enter(MAIN_PARTY);
	} else if (g_cmd == CMD_BAZAAR) {
		xi_zone_bazaar_setting(&g_zone, 1);
		page_leave();
		page_enter(MAIN_BAZAAR);
		g_main_at = g_main_top = 0;
	} else if (g_cmd == CMD_PHOTO) {
		shut_main();
		photo_begin();
	} else if (g_cmd >= CMD_XIFO && !xifo_game()) {
		shut_main();
		say_long("Only on an XI: Forever Offline server.");
	} else if (g_cmd == CMD_XIFO) {
		g_cmd_page = 1;
		g_cmd = CMD_XSQUAD;
	} else if (g_cmd >= CMD_XSQUAD) {
		static const int page[] = { MAIN_XSQUAD, MAIN_XCAMP, MAIN_XHELP,
					    MAIN_XCOOP };

		xifo_open(page[g_cmd - CMD_XSQUAD]);
	} else if (g_cmd == CMD_WIDESCAN) {
		xi_zone_widescan(&g_zone);
		page_leave();
		page_enter(MAIN_SCAN);
		g_main_at = g_main_top = 0;
	} else {
		shut_main();
		/* Linkshell: the Chat tab, saying to the linkshell */
		if (g_cmd == CMD_LINKSHELL)
			g_chat_mode = 4;
		set_tab(g_cmd == CMD_LINKSHELL ? TAB_CHAT : TAB_MAP);
	}
}

/*
 * the first page's D-pad: round its rows and across its columns; L and
 * R to the other page
 */
static void cmd_pad(u32 down)
{
	int at = cmd_place_of(g_cmd);
	int col = at % CMD_COLS, row = at / CMD_COLS;
	int rows;

	if (xifo_game() && down & (KEY_L | KEY_R)) {
		g_cmd_page = (g_cmd_page + 1) % CMD_PAGES;
		g_cmd = g_cmd_page ? CMD_XSQUAD : CMD_XIFO;
		return;
	}
	rows = (cmd_count() + CMD_COLS - 1) / CMD_COLS;

	if (down & KEY_DUP)
		row = (row + rows - 1) % rows;
	if (down & KEY_DDOWN)
		row = (row + 1) % rows;
	if (down & KEY_DLEFT)
		col = (col + CMD_COLS - 1) % CMD_COLS;
	if (down & KEY_DRIGHT)
		col = (col + 1) % CMD_COLS;
	at = row * CMD_COLS + col;
	if (at >= cmd_count())
		at = cmd_count() - 1;
	g_cmd = cmd_id(at);
	if (down & KEY_A)
		cmd_open();
	else if (down & KEY_Y)
		tabpick_open(g_cmd, g_cmd_name[g_cmd]);
}

/*
 * a touch of the first page: the button under it, opened when let go,
 * or held, put on a tab (cmd_press)
 */
static void cmd_touch(int px, int py)
{
	if (tabpick_touch(px, py)) {
		config_save();
		show_main();
		return;
	}
	for (int i = 0; i < cmd_count(); ++i) {
		int x, y;

		cmd_place(i, &x, &y);
		if (px >= x && px < x + CMD_W && py >= y && py < y + CMD_H) {
			g_cmd = cmd_id(i);
			tabslots_press();
			show_main();
			return;
		}
	}
}

/* each frame: a Main Menu button pressed is opened, or put on a tab */
static void cmd_press(void)
{
	switch (tabslots_press_poll()) {
	case TAB_PRESS_OPEN:
		if (g_main != MAIN_TOP)
			return;
		cmd_open();
		if (g_main)
			show_main();
		break;
	case TAB_PRESS_HELD:
		if (g_main != MAIN_TOP)
			return;
		tabpick_open(g_cmd, g_cmd_name[g_cmd]);
		show_main();
		break;
	}
}

/* the item at slot on entity t, or on us when t is -1 */
static void item_on(int slot, int t)
{
	int us = t < 0;
	u32 who = us ? g_login.character : g_zone.entity[t].id;
	u16 index = us ? g_zone.self_index : (u16)t;

	xi_zone_item(&g_zone, who, index, 0, slot);
	log_line("item %u on %08lx\n", g_zone.bag[0][slot].id, who);
}

/* the item at slot, on us, or with on_target on the target if there is one */
static void item_use(int slot, int on_target)
{
	item_on(slot, on_target ? g_target : -1);
}

static void main_pad(u32 down)
{
	u8 slots[XI_BAG_SLOTS];
	int n;

	/* it comes each frame: the page is made again only for a button */
	if (!down)
		return;
	if (g_main == MAIN_PICK)
		list_picks();
	n = g_main == MAIN_TOP		? 3 :
	    g_main == MAIN_ITEMS	? inventory(slots) :
	    g_ui && g_main == MAIN_WORN ? 16 :
	    g_main == MAIN_PICK		? g_npick :
	    g_main == MAIN_PARTY	? party_rows() :
	    xifo_page(g_main)		? xifo_rows() :
	    g_main >= MAIN_CHR_HOME	? chr_page_rows() :
					  log_page_rows();
	if (!tabpick_is_open() &&
	    (down & KEY_X || (g_ui && g_main == MAIN_TOP && down & KEY_B))) {
		shut_main();
		return;
	}
	if (g_ui && g_main == MAIN_TOP && tabpick_pad(down)) {
		config_save();
		show_main();
		return;
	}
	if (g_ui && g_main == MAIN_TOP) {
		cmd_pad(down);
		if (g_main)
			show_main();
		return;
	}
	if (hotbar_page(g_main)) {
		hotbar_pad(down);
		show_main();
		return;
	}
	if (xifo_page(g_main)) {
		list_move(down, n, PAGE_ROWS, &g_main_at, &g_main_top);
		xifo_pad(down);
		show_main();
		return;
	}
	if (pf_page(g_main)) {
		list_move(down, pf_rows(), PAGE_ROWS, &g_main_at, &g_main_top);
		pf_pad(down);
		show_main();
		return;
	}
	if (g_ui && g_main == MAIN_WORN &&
	    down & (KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT)) {
		worn_move(down);
		show_main();
		return;
	}
	if (g_main == MAIN_ITEMS &&
	    item_drop_pad(down, g_main_at < n ? slots[g_main_at] : -1)) {
		show_main();
		return;
	}
	list_move(down, n, g_ui ? PAGE_ROWS : MAIN_ROWS, &g_main_at,
		  &g_main_top);
	if (g_main == MAIN_CONFIG) {
		config_pad(down);
	} else if (g_main == MAIN_SCAN && down & (KEY_A | KEY_Y)) {
		scan_pad(down);
	} else if (g_main == MAIN_BAZAAR) {
		bazaar_pad(down);
	} else if (g_main == MAIN_SETS) {
		sets_pad(down);
	} else if (g_main == MAIN_BLACK && down & KEY_A) {
		if (g_main_at < g_zone.nblack)
			xi_zone_blacklist(&g_zone, g_zone.black[g_main_at].id,
					  g_zone.black[g_main_at].name, 0);
		return;
	} else if (g_main == MAIN_MOUNTS && down & KEY_A) {
		mount_call();
		return;
	} else if (g_main == MAIN_SEA && down & KEY_A) {
		sea_tell();
		return;
	} else if (down & KEY_Y && g_main == MAIN_WORN && g_ui) {
		page_leave();
		page_enter(MAIN_SETS);
	} else if (g_main == MAIN_PARTY) {
		party_pad(down);
	} else if (g_main == MAIN_SYNTH) {
		synth_pad(down);
	} else if (g_main == MAIN_EMOTE) {
		emote_pad(down);
	} else if (g_main >= MAIN_CHR_HOME) {
		chr_pad(down);
	} else if (g_main >= MAIN_STATUS_MENU) {
		stats_pad(down);
	} else if (g_main >= MAIN_QUESTS) {
		log_pad(down);
	} else if (down & KEY_A && g_main == MAIN_TOP) {
		int page = MAIN_STATUS + g_main_at;

		page_leave();
		page_enter(page);
	} else if (down & KEY_A && g_main == MAIN_WORN && g_ui) {
		pick_enter();
	} else if (down & KEY_A && g_main == MAIN_PICK) {
		pick_wear();
	} else if (down & (KEY_A | KEY_Y) && g_main == MAIN_ITEMS &&
		   g_main_at < n) {
		/* gear is worn or taken off with A, anything else used */
		if (!(down & KEY_A) || !item_wear(slots[g_main_at]))
			item_use(slots[g_main_at], !!(down & KEY_Y));
	} else if (down & KEY_SELECT && g_main == MAIN_ITEMS) {
		xi_zone_sort(&g_zone, 0);
	} else if (down & KEY_B && g_main == MAIN_PICK) {
		page_enter(MAIN_WORN);
	} else if (down & KEY_B && g_main == MAIN_TOP) {
		shut_main();
		return;
	} else if (down & KEY_B) {
		page_leave();
		page_enter(g_main == MAIN_STATUS ? MAIN_STATUS_MENU : MAIN_TOP);
	}
	show_main();
}

/*
 * The command menu (A), on the Main tab's rows 20 to 27: what can be
 * done, then a list of the spells, job abilities or weapon skills we
 * know (0x0AA, 0x0AC), used on the target or on us
 */
enum {
	DO_HOME,
	DO_ATTACK,
	DO_DISENGAGE,
	DO_RANGED,
	DO_BAZAAR,
	DO_FISH,
	DO_TALK,
	DO_MAGIC,
	DO_ABILITY,
	DO_SKILL,
	DO_TRADE,
	DO_CHECK,
	DO_BAGS,
	DO_TRUST,
	DO_CHAT,
	DO_INVITE,
	DO_KICK,
	DO_LEADER,
	DO_ALLIANCE,
	DO_MOUNT,
	DO_DISMOUNT,
	DO_DIG,
	DO_BLACKLIST,
	DOS
};
#define MENU_ROWS 6
static int g_menu_list; /* 0 for the first page, else DO_MAGIC... */
/* the Magic list's kind of spell (MAGIC_ALL...); -1 while choosing one */
static int g_magic_kind = -1;
static int g_menu_at, g_menu_top, g_menu_n;
static u16 g_menu_ids[1024];
/* where each list's cursor was */
static int g_list_at[DOS], g_list_top[DOS];
/*
 * in each Magic school and Abilities kind ([0] and [1]): where it was,
 * KINDS_MOST more than either has
 */
#define KINDS_MOST 16
static int g_kind_at[2][KINDS_MOST], g_kind_top[2][KINDS_MOST];

static int known(int what, u16 *ids);
static void talk_to(int i);
static void trade_ask(int i);
static void tell(int i);
static int other_player(int i);
static int npc(int i);

/*
 * What is offered in a trade: inventory slots and how many of each, kept
 * till the trade is handed over or let go
 */
static u8 g_offer_slot[XI_TRADE_SLOTS];
static u32 g_offer_count[XI_TRADE_SLOTS];
/* each offer's slot in a player trade's window */
static u8 g_offer_at[XI_TRADE_SLOTS];
static int g_noffer;
/*
 * A trade with another player: open, with whom, asked of us and not yet
 * answered, and who has confirmed it as it stands
 */
static int g_ptrade, g_trade_prompt, g_we_ok, g_they_ok;
/* a party invite come and not yet answered */
static int g_invite_prompt;

/*
 * CatsEyeXI's Party Finder, as its partyfinder add-on (MIT,
 * github.com/CatsAndBoats/cexi-addons) speaks to the server in 0x1A2:
 * the listings by category, registering as looking for a group (LFG) or
 * for members (LFM), and join requests. The byte at +4 says what a
 * packet is. Nothing is sent until the page is opened, so other servers
 * never see it.
 */
enum { PF_REGISTER = 1, PF_WITHDRAW, PF_REFRESH, PF_JOIN = 8, PF_RESPOND };
enum {
	PF_CLEAR,
	PF_ENTRY,
	PF_END,
	PF_REGISTERED,
	PF_WITHDRAWN,
	PF_JOIN_ASKED = 11,
	PF_JOIN_RESULT,
	PF_CHANGED = 14
};
enum { PF_UNASKED, PF_ASKED, PF_ON, PF_NONE };
#define PF_MOST 64
#define PF_WAIT_MS 6000 /* the add-on's wait for an answer, three times */
#define PF_TRIES 3
#define PF_ASKS 4
static const char *const g_pf_cats[] = { "All",	 "EXP",	   "Mission",
					 "BCNM", "Mentor", "Venture" };
static const char *const g_pf_roles[] = { "Any", "Tank", "Healer", "Support",
					  "DPS" };
struct pf_entry {
	u32 id;
	u8 cat, job, level, sub, sub_level, role, kind, size;
	char name[17], comment[65];
};
static struct pf_entry g_pf[PF_MOST], g_pf_new[PF_MOST];
static int g_npf, g_npf_new, g_pf_state, g_pf_tries;
static u64 g_pf_asked;
static int g_pf_cat; /* the category shown, 0 all */
static int g_pf_registered;
static char g_pf_leader[17]; /* asked to join: this leader's invite is taken */
/* what Register sends: LFG (1) or LFM (2), and the rest */
static int g_pf_kind = 1, g_pf_reg_cat = 1, g_pf_role, g_pf_auto, g_pf_min;
static char g_pf_comment[61];
/* join requests to our listing, the first in the prompt */
static struct {
	char name[17];
	u8 job, level, role;
} g_pf_ask[PF_ASKS];
static int g_pf_asks, g_pf_prompt;
/* a Raise (1) or a Tractor (2) offered and not yet answered (0x0F9) */
static int g_res_prompt;
static u32 g_trade_with;

/* a list of the first page's, its cursor where it was */
static void list_enter(int what)
{
	g_menu_list = what;
	g_magic_kind = -1;
	if (what == DO_TRADE)
		g_noffer = 0;
	g_menu_n = known(what, g_menu_ids);
	g_menu_at = g_list_at[what];
	g_menu_top = g_list_top[what];
	list_move(0, g_menu_n, g_ui ? PAGE_ROWS : MENU_ROWS, &g_menu_at,
		  &g_menu_top);
}

/* a player not us and not of our party: one to tell, trade and check */
static int other_player(int i)
{
	return i >= 0 && i != g_zone.self_index && g_zone.entity[i].is_player &&
	       !in_party(i);
}

/* an NPC or an object: A talks to it or opens it at once */
static int npc(int i)
{
	return i >= 0 && i != g_zone.self_index && !monster(i) &&
	       !g_zone.entity[i].is_player && !in_party(i);
}

/* Trust is offered with any nation's Trust permit (key items) */
static int trust_permit(void)
{
	return have_key_item(2497) || have_key_item(2499) ||
	       have_key_item(2501);
}

/* a fishing rod in the ranged slot: its skill (equip.bin's +14) 48 */
#define SKILL_FISHING 48
static int rod_worn(void)
{
	const struct xi_worn *w = &g_zone.worn[2];
	const u8 *row;

	if (!w->slot || w->bag >= XI_BAGS || w->slot >= XI_BAG_SLOTS)
		return 0;
	row = gear_row(g_zone.bag[w->bag][w->slot].id);
	return row && g_gear_row >= 16 && row[14] == SKILL_FISHING;
}

static int menu_top(u8 *what)
{
	int n = 0;

	if (we_are_dead()) {
		what[n++] = DO_HOME;
		return n;
	}
	/*
	 * as the game's: a monster is fought, another player told and
	 * traded with, both checked; a party member (a trust too) and we
	 * have Magic, Abilities and Items. An NPC has no menu: A talks.
	 */
	if (monster(g_target))
		what[n++] = g_engaged ? DO_DISENGAGE : DO_ATTACK;
	/* with a ranged weapon or ammunition worn (slots 2 and 3) */
	if (monster(g_target) && (g_zone.worn[2].slot || g_zone.worn[3].slot))
		what[n++] = DO_RANGED;
	else if (other_player(g_target))
		what[n++] = DO_CHAT;
	what[n++] = DO_MAGIC;
	what[n++] = DO_ABILITY;
	if (trust_permit())
		what[n++] = DO_TRUST;
	what[n++] = DO_BAGS;
	if (other_player(g_target))
		what[n++] = DO_TRADE;
	/*
	 * ourselves targeted with a fishing rod worn, as the game offers
	 * Fish; the server says whether there is water to fish in
	 */
	if (g_target == g_zone.self_index && rod_worn())
		what[n++] = DO_FISH;
	/* ourselves: the mounts we know, or getting off one */
	if (g_target == g_zone.self_index && riding()) {
		if (g_zone.status == ON_CHOCOBO)
			what[n++] = DO_DIG;
		what[n++] = DO_DISMOUNT;
	} else if (g_target == g_zone.self_index && mount_count()) {
		what[n++] = DO_MOUNT;
	}
	/* a player who sells (0x00D's BazaarFlag), in a party or not */
	if (g_target >= 0 && g_target != g_zone.self_index &&
	    g_zone.entity[g_target].is_player && g_zone.entity[g_target].bazaar)
		what[n++] = DO_BAZAAR;
	if (monster(g_target) || other_player(g_target))
		what[n++] = DO_CHECK;
	if (other_player(g_target))
		what[n++] = DO_BLACKLIST;
	if (other_player(g_target) && we_lead())
		what[n++] = DO_INVITE;
	/* a party's leader may ask another party's to join an alliance */
	if (other_player(g_target) && we_lead() && g_zone.nmembers > 1)
		what[n++] = DO_ALLIANCE;
	/* a member of ours, not us, when we lead */
	if (g_target >= 0 && g_target != g_zone.self_index &&
	    g_zone.entity[g_target].is_player && in_party(g_target) &&
	    we_lead()) {
		what[n++] = DO_KICK;
		what[n++] = DO_LEADER;
	}
	return n;
}

static const char *do_name(int what)
{
	static const char *const name[] = {
		"Return to home point",
		"Attack",
		"Disengage",
		"Ranged Attack",
		"Bazaar",
		"Fish",
		"Talk",
		"Magic",
		"Abilities",
		"Weapon skills",
		"Trade",
		"Check",
		"Items",
		"Trust",
		"Chat",
		"Invite to party",
		"Kick from party",
		"Make leader",
		"Invite to alliance",
		"Mount",
		"Dismount",
		"Dig",
		"Blacklist",
	};

	return name[what];
}

/* where an inventory slot is in the offer, or -1 */
static int offered(int slot)
{
	for (int k = 0; k < g_noffer; ++k)
		if (g_offer_slot[k] == slot)
			return k;
	return -1;
}

/*
 * The kinds the Magic list is in, by the spell's skill (spellinfo.bin),
 * or for Blue Magic, Geomancy and Trusts by its number
 */
enum {
	MAGIC_ALL,
	MAGIC_HEALING,
	MAGIC_ENHANCING,
	MAGIC_ENFEEBLING,
	MAGIC_ELEMENTAL,
	MAGIC_DIVINE,
	MAGIC_DARK,
	MAGIC_SUMMONING,
	MAGIC_NINJUTSU,
	MAGIC_SONGS,
	MAGIC_BLUE,
	MAGIC_GEOMANCY,
	MAGIC_TRUST,
	MAGIC_OTHER,
	MAGIC_KINDS
};
static const char *const magic_kind_name[MAGIC_KINDS] = {
	"All",	      "Healing",  "Enhancing", "Enfeebling", "Elemental",
	"Divine",     "Dark",	  "Summoning", "Ninjutsu",   "Songs",
	"Blue Magic", "Geomancy", "Trust",     "Other",
};

/*
 * Abilities' kinds, as the game's Abilities: each a bit table of 0x0AC's
 * and its names' place in abilities.bin. A pet command is used as job
 * ability 512 and its number; traits are only read.
 */
enum { ABIL_JOB, ABIL_SKILL, ABIL_PET, ABIL_TRAIT, ABIL_KINDS };
static const char *const ability_kind_name[ABIL_KINDS] = {
	"Job Abilities", "Weapon Skills", "Pet Commands", "Job Traits"
};
static const u16 ability_names_at[ABIL_KINDS] = { 512, 0, 1024, 1536 };

static const u8 *ability_bits(int kind, int *nbits)
{
	*nbits = kind == ABIL_TRAIT ? 256 : 512;
	return kind == ABIL_JOB	  ? g_zone.job_abilities :
	       kind == ABIL_SKILL ? g_zone.weapon_skills :
	       kind == ABIL_PET	  ? g_zone.pet_abilities :
				    g_zone.traits;
}

static int magic_kind(u16 id)
{
	const u8 *r;

	if (id >= 896)
		return MAGIC_TRUST;
	if (id >= 768)
		return MAGIC_GEOMANCY;
	if (id >= 512)
		return MAGIC_BLUE;
	r = spell_row(id);
	switch (r ? r[7] : 0) {
	case 32:
		return MAGIC_DIVINE;
	case 33:
		return MAGIC_HEALING;
	case 34:
		return MAGIC_ENHANCING;
	case 35:
		return MAGIC_ENFEEBLING;
	case 36:
		return MAGIC_ELEMENTAL;
	case 37:
		return MAGIC_DARK;
	case 38:
		return MAGIC_SUMMONING;
	case 39:
		return MAGIC_NINJUTSU;
	case 40:
	case 41:
	case 42:
		return MAGIC_SONGS;
	default:
		return MAGIC_OTHER;
	}
}

/*
 * The numbers of what we know of one kind; for a trade, the inventory's
 * slots that hold something, gil's first. For magic, the spells of
 * g_magic_kind, or while it is being chosen, the kinds we know any of.
 */
static int known(int what, u16 *ids)
{
	if (what == DO_TRADE) {
		int n = 0;

		for (int i = 0; i < XI_BAG_SLOTS; ++i)
			if (g_zone.bag[0][i].id && g_zone.bag[0][i].count)
				ids[n++] = (u16)i;
		return n;
	}
	if (what == DO_ABILITY) {
		int n = 0, nbits;

		for (int k = 0; k < ABIL_KINDS; ++k) {
			const u8 *bits = ability_bits(k, &nbits);

			if (g_magic_kind >= 0 && k != g_magic_kind)
				continue;
			for (int i = 1; i < nbits; ++i) {
				if (!((bits[i / 8] >> (i % 8)) & 1))
					continue;
				/* while a kind is chosen: the kinds held */
				if (g_magic_kind < 0) {
					ids[n++] = (u16)k;
					break;
				}
				ids[n++] = (u16)i;
			}
		}
		return n;
	}
	const u8 *bits = what == DO_MAGIC ? g_zone.spells :
					    g_zone.weapon_skills;
	int nbits = what == DO_MAGIC ? 1024 : 512, n = 0;

	for (int i = 1; i < nbits; ++i)
		if ((bits[i / 8] >> (i % 8)) & 1 &&
		    (what != DO_MAGIC || g_magic_kind <= MAGIC_ALL ||
		     magic_kind((u16)i) == g_magic_kind))
			ids[n++] = (u16)i;
	if (what == DO_MAGIC && g_magic_kind < 0) {
		u8 have[MAGIC_KINDS] = { 0 };

		for (int k = 0; k < n; ++k)
			have[magic_kind(ids[k])] = 1;
		have[MAGIC_ALL] = n > 0;
		n = 0;
		for (int k = 0; k < MAGIC_KINDS; ++k)
			if (have[k])
				ids[n++] = (u16)k;
	}
	return n;
}

/*
 * The Magic or Abilities list at a kind's spells or abilities, or back
 * at the kinds (-1)
 */
static void magic_kind_enter(int kind)
{
	g_magic_kind = kind;
	g_menu_n = known(g_menu_list, g_menu_ids);
	g_menu_at = kind < 0 ? g_list_at[g_menu_list] :
			       g_kind_at[g_menu_list == DO_ABILITY][kind];
	g_menu_top = kind < 0 ? g_list_top[g_menu_list] :
				g_kind_top[g_menu_list == DO_ABILITY][kind];
	list_move(0, g_menu_n, g_ui ? PAGE_ROWS : MENU_ROWS, &g_menu_at,
		  &g_menu_top);
}

/* a job ability's name is the ability table's 512 on */
static const char *known_name(int what, u16 id)
{
	if (what == DO_TRADE)
		return id == 0 ? "Gil" : item_name(g_zone.bag[0][id].id);
	if (what == DO_MAGIC && g_magic_kind < 0)
		return id < MAGIC_KINDS ? magic_kind_name[id] : "";
	if (what == DO_ABILITY && g_magic_kind < 0)
		return id < ABIL_KINDS ? ability_kind_name[id] : "";
	if (what == DO_ABILITY)
		return name_in(&g_ability_names,
			       ability_names_at[g_magic_kind] + id);
	return what == DO_MAGIC ? name_in(&g_spell_names, id) :
				  name_in(&g_ability_names, id);
}

static int choosing_kind(void);

/* a spell's element's picture in ui.pak (spellinfo.bin), or NULL */
static const char *element_image(u16 spell)
{
	static const char *const element[8] = {
		"elfire",   "elice",   "elwind", "elearth",
		"elthunde", "elwater", "elholy", "eldark",
	};
	const u8 *r = spell_row(spell);

	return r && r[6] < 8 ? element[r[6]] : NULL;
}

static void menu_row(int k, struct row *r)
{
	u8 top[DOS];

	if (g_menu_list) {
		snprintf(r->left, sizeof(r->left), "%s",
			 known_name(g_menu_list, g_menu_ids[k]));
		if (g_menu_list == DO_ABILITY && !choosing_kind()) {
			snprintf(r->tag, sizeof(r->tag), "%s",
				 g_magic_kind == ABIL_SKILL ? "WS" :
				 g_magic_kind == ABIL_TRAIT ? "JT" :
							      "JA");
			r->tag_colour =
				g_magic_kind == ABIL_SKILL ? 0xB43C3CFFu :
				g_magic_kind == ABIL_TRAIT ? 0x3C8C64FFu :
							     0xB4783CFFu;
		}
		if (g_menu_list == DO_ABILITY && !choosing_kind()) {
			u32 wait = g_magic_kind == ABIL_JOB ?
					   ability_wait(g_menu_ids[k]) :
					   0;

			if (wait)
				snprintf(r->right, sizeof(r->right),
					 "%lu:%02lu",
					 (unsigned long)(wait / 60000),
					 (unsigned long)(wait / 1000 % 60));
			if (wait || g_magic_kind == ABIL_TRAIT ||
			    (g_magic_kind == ABIL_SKILL &&
			     (g_zone.tp < 1000 || !g_engaged)))
				r->colour = UI_GREY;
		}
		/* a spell: its MP, or how long till it can be cast again */
		if (g_menu_list == DO_MAGIC && !choosing_kind()) {
			const u8 *sr = spell_row(g_menu_ids[k]);
			u32 wait = spell_wait(g_menu_ids[k]);
			u16 mp = 0;

			r->image = element_image(g_menu_ids[k]);
			if (sr)
				memcpy(&mp, sr + 2, 2);
			if (wait)
				snprintf(r->right, sizeof(r->right),
					 "%lu:%02lu",
					 (unsigned long)(wait / 60000),
					 (unsigned long)(wait / 1000 % 60));
			else if (mp)
				snprintf(r->right, sizeof(r->right), "%u MP",
					 mp);
			if (wait || mp > g_zone.mp)
				r->colour = UI_GREY;
		}
		if (g_menu_list == DO_TRADE) {
			int slot = g_menu_ids[k], o = offered(slot);
			unsigned long have = g_zone.bag[0][slot].count;

			if (slot)
				r->icon = g_zone.bag[0][slot].id;

			if (o >= 0) {
				snprintf(r->right, sizeof(r->right),
					 "%lu of %lu",
					 (unsigned long)g_offer_count[o], have);
				r->colour = UI_GOLD;
			} else if (have > 1) {
				snprintf(r->right, sizeof(r->right), "%lu",
					 have);
			}
		}
		return;
	}
	menu_top(top);
	snprintf(r->left, sizeof(r->left), "%s", do_name(top[k]));
}

/* the Magic or Abilities list showing its kinds */
static int choosing_kind(void)
{
	return (g_menu_list == DO_MAGIC || g_menu_list == DO_ABILITY) &&
	       g_magic_kind < 0;
}

/* the command menu as a page of ours: the target's name and HP above */
static void page_menu(int n)
{
	static const char *const list_name[] = {
		[DO_MAGIC] = "Magic",
		[DO_ABILITY] = "Abilities",
		[DO_SKILL] = "Weapon Skills",
		[DO_TRADE] = "Trade",
	};
	const struct xi_entity *t = g_target >= 0 ? &g_zone.entity[g_target] :
						    NULL;
	char title[32], hp[16] = "";

	if (g_menu_list == DO_MAGIC && g_magic_kind >= 0)
		snprintf(title, sizeof(title), "%s",
			 magic_kind_name[g_magic_kind]);
	else if (g_menu_list == DO_ABILITY && g_magic_kind >= 0)
		snprintf(title, sizeof(title), "%s",
			 ability_kind_name[g_magic_kind]);
	else if (g_menu_list)
		snprintf(title, sizeof(title), "%s", list_name[g_menu_list]);
	else
		snprintf(title, sizeof(title), "%s",
			 t ? shown_name(t) : "Commands");
	if (t)
		snprintf(hp, sizeof(hp), "HP %u%%", t->hpp);
	if (g_ptrade && g_menu_list == DO_TRADE)
		snprintf(title, sizeof(title), "Trade: %s",
			 name_of(g_trade_with));
	page_list(title, hp, g_menu_list ? g_menu_n : n, g_menu_at, g_menu_top,
		  menu_row, "None known.",
		  g_ptrade && g_menu_list == DO_TRADE ?
			  "A: offer  L/R: count  Y: confirm  B: cancel" :
		  g_menu_list == DO_TRADE ?
			  "A: offer  Left/Right: how many  Y: hand over" :
		  g_menu_list == DO_ABILITY && g_magic_kind == ABIL_TRAIT ?
			  "B: back" :
		  g_menu_list && !choosing_kind() ?
			  "A: on target  Y: on you  B: back" :
			  "A: choose  B: back");
}

static void show_menu(void)
{
	u8 top[DOS];
	int n = menu_top(top);

	if (g_ui && g_res_prompt && !g_menu) {
		page_list(g_res_prompt == 1 ? "Raise" : "Tractor", "", 0, 0, 0,
			  menu_row,
			  g_res_prompt == 1 ? "Accept revival?" :
					      "Accept Tractor?",
			  "A: yes  B: no");
		return;
	}
	if (g_ui && g_pf_prompt && !g_menu) {
		char line[64];

		snprintf(
			line, sizeof(line), "%s (%s%u, %s) asks to join.",
			g_pf_ask[0].name, job_name(g_pf_ask[0].job),
			g_pf_ask[0].level,
			g_pf_roles[g_pf_ask[0].role < 5 ? g_pf_ask[0].role : 0]);
		page_list("Party Finder", "", 0, 0, 0, menu_row, line,
			  "A: accept  B: decline");
		return;
	}
	if (g_ui && g_invite_prompt && !g_menu) {
		char line[48];

		snprintf(line, sizeof(line), "%s invites you.",
			 g_zone.invite_name);
		page_list("Party", "", 0, 0, 0, menu_row, line,
			  "A: join  B: decline");
		return;
	}
	if (g_ui && g_trade_prompt && !g_menu) {
		char line[48];

		snprintf(line, sizeof(line), "%s wishes to trade.",
			 name_of(g_trade_with));
		page_list("Trade", "", 0, 0, 0, menu_row, line,
			  "A: accept  B: decline");
		return;
	}
	if (g_ui) {
		if (g_menu)
			page_menu(n);
		else
			page_closed();
		return;
	}
	/* a menu shows over the map's place: the text back */
	if (g_menu && g_tab != TAB_MAIN)
		set_tab(TAB_MAIN);
	on_tab(TAB_MAIN);
	printf("\x1b[20;0H");
	for (int r = 0; r < MENU_ROWS + 2; ++r) {
		int k = g_menu_top + r;

		if (g_menu && !g_menu_list && r < n)
			printf("%c %s", r == g_menu_at ? '>' : ' ',
			       do_name(top[r]));
		else if (g_menu && g_menu_list && r < MENU_ROWS && k < g_menu_n)
			printf("%c %.36s", k == g_menu_at ? '>' : ' ',
			       known_name(g_menu_list, g_menu_ids[k]));
		else if (g_menu && g_menu_list && !g_menu_n && !r)
			printf("  none known");
		else if (g_menu && r == MENU_ROWS + 1)
			printf(g_menu_list && !choosing_kind() ?
				       "A: on target  Y: on you  B: back" :
				       "A: choose  B: back");
		printf("\x1b[K\n");
	}
	on_tab(TAB_DEBUG);
}

/*
 * The command chosen last (a DO_ value, attacking and letting go as
 * one), where the menu opens again; -1 for none yet
 */
static int g_menu_last = -1;

static int same_command(int a, int b)
{
	int fight_a = a == DO_ATTACK || a == DO_DISENGAGE;
	int fight_b = b == DO_ATTACK || b == DO_DISENGAGE;

	return a == b || (fight_a && fight_b);
}

static void open_menu(void)
{
	u8 top[DOS];
	int n = menu_top(top);

	g_menu = 1;
	g_menu_list = 0;
	g_menu_at = g_menu_top = 0;
	for (int k = 0; k < n; ++k)
		if (same_command(top[k], g_menu_last))
			g_menu_at = k;
}

/*
 * A spell (XI_MAGIC), weapon skill or job ability on entity t, or on us:
 * on us too with no t, and, as the game's, when it may not be used on t
 * but may on us (Enaero on a monster). A pet command is job ability 512
 * and its number.
 */
static void use_on(int action, u16 id, int t, int on_us)
{
	int us = on_us || t < 0 ||
		 (action == XI_MAGIC && magic_kind(id) == MAGIC_TRUST);

	if (!us && action != XI_WEAPON_SKILL) {
		u16 can = action == XI_MAGIC ? spell_targets(id) :
					       ability_targets(id);
		int fits = monster(t) ? can & TARGETS_ENEMY :
					can & ~TARGETS_US & ~TARGETS_ENEMY;

		us = can && !fits && (can & TARGETS_US);
	}
	u32 who = us ? g_login.character : g_zone.entity[t].id;
	u16 index = us ? g_zone.self_index : (u16)t;

	if (action == XI_JOB_ABILITY)
		ability_used(id);
	xi_zone_use(&g_zone, who, index, action, id);
	log_line("use %d %u on %08lx\n", action, id, who);
}

/* the list's entry at the cursor as a hotbar slot; HB_EMPTY for none */
static struct hb_slot menu_slot(void)
{
	struct hb_slot s = { HB_EMPTY, 0 };

	if (!g_menu || !g_menu_list || choosing_kind() || !g_menu_n)
		return s;
	s.id = g_menu_ids[g_menu_at];
	if (g_menu_list == DO_MAGIC)
		s.kind = HB_MAGIC;
	else if (g_menu_list == DO_SKILL)
		s.kind = HB_SKILL;
	else if (g_menu_list == DO_ABILITY)
		s.kind = g_magic_kind == ABIL_JOB   ? HB_ABILITY :
			 g_magic_kind == ABIL_SKILL ? HB_SKILL :
			 g_magic_kind == ABIL_PET   ? HB_PET :
						      HB_EMPTY;
	return s;
}

/*
 * The cross hotbar (hotbar.c): ZL or ZR held and a D-pad or face button
 * uses a slot, or, over a list of what can go in one, sets it. So does
 * R, with two layers of its own; bind_paging() keeps it paging those
 * lists too. The slots show over the world (crossbar(), rbar()).
 *
 * Each character keeps its own in HOTBAR_DIR, read as it enters the
 * world (hotbar_enter()). HOTBAR_FILE is the one used without a sign-in,
 * and what a character with none of its own starts from.
 */
#define HOTBAR_FILE "sdmc:/3ds/xinet/hotbar.cfg"
#define HOTBAR_DIR "sdmc:/3ds/xinet/hotbars"
static struct hotbar g_hb;
static char g_hb_path[96] = HOTBAR_FILE; /* "" when it must not be written */
static u8 g_hb_job; /* the job hotbar_job() last saw */
static int g_hb_layer = -1; /* the layer held, or -1 */
/* the Hotbar page's tab, and the macro its Edit page shows */
enum { HB_TAB_BARS, HB_TAB_MACROS, HB_TAB_PRESETS, HB_TAB_LIBRARY, HB_TABS };
static int g_hb_tab, g_hb_bar, g_hb_edit;
/* the slot picked up on the Bars tab, or -1, and its layer */
static int g_hb_moving = -1, g_hb_moving_bar;

static void hotbar_save(void)
{
	if (g_hb_path[0] && !hb_save(&g_hb, g_hb_path))
		log_line("hotbar: %s not written\n", g_hb_path);
}

static int bit_of(const u8 *bits, int nbits, int id)
{
	return id > 0 && id < nbits && (bits[id / 8] >> (id % 8)) & 1;
}

/* the first inventory slot that holds item id, or -1 */
static int item_slot(u16 id)
{
	for (int i = 1; i < XI_BAG_SLOTS; ++i)
		if (g_zone.bag[0][i].id == id && g_zone.bag[0][i].count)
			return i;
	return -1;
}

static const char *slot_name(const struct hb_slot *s)
{
	switch (s->kind) {
	case HB_MAGIC:
		return name_in(&g_spell_names, s->id);
	case HB_ABILITY:
		return name_in(&g_ability_names, 512 + s->id);
	case HB_PET:
		return name_in(&g_ability_names, 1024 + s->id);
	case HB_SKILL:
		return name_in(&g_ability_names, s->id);
	case HB_ITEM:
		return item_name(s->id);
	case HB_MACRO:
		return s->id < g_hb.nmacros ? g_hb.macro[s->id].name : "?";
	default:
		return "";
	}
}

/*
 * Whether a slot's action may be used now, as the lists grey theirs:
 * known, off its recast, with the MP or TP for it. *wait is the recast's
 * milliseconds left.
 */
static int slot_ready(const struct hb_slot *s, u32 *wait)
{
	const u8 *r;
	u16 mp = 0;

	*wait = 0;
	switch (s->kind) {
	case HB_MAGIC:
		*wait = spell_wait(s->id);
		r = spell_row(s->id);
		if (r)
			memcpy(&mp, r + 2, 2);
		return bit_of(g_zone.spells, 1024, s->id) && !*wait &&
		       mp <= g_zone.mp;
	case HB_ABILITY:
		*wait = ability_wait(s->id);
		return bit_of(g_zone.job_abilities, 512, s->id) && !*wait;
	case HB_PET:
		*wait = ability_wait(s->id + 512);
		return bit_of(g_zone.pet_abilities, 512, s->id) && !*wait;
	case HB_SKILL:
		return bit_of(g_zone.weapon_skills, 512, s->id) &&
		       g_zone.tp >= 1000 && g_engaged;
	case HB_ITEM:
		return item_slot(s->id) >= 0;
	case HB_MACRO:
		return s->id < g_hb.nmacros;
	default:
		return 0;
	}
}

static void macro_start(int m);

/*
 * A slot's action on entity t, or on us. An item goes on us, unless the
 * target is one of our party.
 */
static void slot_use(const struct hb_slot *s, int t, int on_us)
{
	char line[64];
	int slot;

	switch (s->kind) {
	case HB_MAGIC:
		use_on(XI_MAGIC, s->id, t, on_us);
		break;
	case HB_ABILITY:
		use_on(XI_JOB_ABILITY, s->id, t, on_us);
		break;
	case HB_PET:
		use_on(XI_JOB_ABILITY, s->id + 512, t, on_us);
		break;
	case HB_SKILL:
		use_on(XI_WEAPON_SKILL, s->id, t, on_us);
		break;
	case HB_ITEM:
		slot = item_slot(s->id);
		if (slot >= 0) {
			item_on(slot, !on_us && t >= 0 && in_party(t) ? t : -1);
		} else {
			snprintf(line, sizeof(line), "You have no %s.",
				 item_name(s->id));
			say_coloured(line, BAD_COLOUR);
		}
		break;
	case HB_MACRO:
		macro_start(s->id);
		break;
	}
}

/* the spell, ability or skill chosen, on the target, or on us */
static void menu_use(int on_us)
{
	struct hb_slot s = menu_slot();

	slot_use(&s, g_target, on_us);
}

/*
 * A macro being run (g_run, -1 for none): its next line, and when that
 * may go. A zone change stops it.
 */
static int g_run = -1, g_run_line;
static u64 g_run_at;
static u16 g_run_zone;

/*
 * A sub-target (<stpc>, <stnpc>, <stpt>, <stal>, <st>), picked as the
 * game's: the first a run of a macro meets pauses it, and the D-pad goes
 * through who may be picked, shown as the target. A picks, and the
 * run's later sub-targets are that one. B skips the run's sub-target
 * lines, so a line after them can fall back (Cure <stpc>, Cure <me>).
 * g_run_st is the pick: ST_UNSET, ST_SKIP, -1 us, or an entity.
 */
#define ST_ASK -3
#define ST_UNSET -4
#define ST_SKIP -5
#define ST_MOST 32
static int g_st_open, g_st_at, g_st_n, g_st_was, g_run_st = ST_UNSET;
static int g_st_list[ST_MOST];
static char g_st_what[HB_LINE];

static void macro_start(int m)
{
	if (m < 0 || m >= g_hb.nmacros)
		return;
	g_run = m;
	g_run_line = 0;
	g_run_at = 0;
	g_run_zone = g_zone.zone;
	g_run_st = ST_UNSET;
}

static void macro_stop(void)
{
	if (g_st_open)
		g_target = g_st_was;
	g_st_open = 0;
	g_run = -1;
}

/* the letters and digits of s, as a file's name has them */
static void hotbar_plain(char *to, size_t n, const char *s)
{
	size_t k = 0;

	for (; *s && k + 1 < n; ++s)
		if (isalnum((unsigned char)*s))
			to[k++] = *s;
	to[k] = 0;
}

/*
 * A character's file name in HOTBAR_DIR, without its ".cfg". A PC's
 * address changes with its network, so it is left out. The servers inside
 * this console are named, as their character ids start alike.
 */
static void hotbar_key(char *key, size_t n, const char *server,
		       const char *name, u32 id)
{
	char plain[20];
	int own = !strcmp(server, LOCAL_SERVER);

	hotbar_plain(plain, sizeof(plain), name);
	snprintf(key, n, "%s%s%s_%lu", own ? LOCAL_SERVER : "", own ? "_" : "",
		 plain, (unsigned long)id);
}

/* the note of which character a visit's sign-in is, at home */
static void visit_note_path(char *path, size_t n, const char *login)
{
	char plain[36];

	hotbar_plain(plain, sizeof(plain), login);
	snprintf(path, n, HOTBAR_DIR "/%s.visit", plain);
}

static void visit_note(const char *login, const char *home, const char *name,
		       u32 id)
{
	char path[96], key[48];
	FILE *f;

	mkdir(HOTBAR_DIR, 0777);
	visit_note_path(path, sizeof(path), login);
	hotbar_key(key, sizeof(key), home, name, id);
	f = io_fopen(path, "w");
	if (!f) {
		log_line("hotbar: %s not written\n", path);
		return;
	}
	fprintf(f, "%s\n", key);
	fclose(f);
}

/* on a visit, key becomes the home character's, when its note is there */
static void visit_home_key(char *key, size_t n)
{
	char path[96], login[64], password[64], line[48] = "";
	FILE *f;

	net_account_path(g_profile, path, sizeof(path));
	if (!account_load(path, login, sizeof(login), password,
			  sizeof(password)))
		return;
	memset(password, 0, sizeof(password));
	visit_note_path(path, sizeof(path), login);
	f = io_fopen(path, "r");
	if (!f)
		return;
	if (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0])
			snprintf(key, n, "%s", line);
	}
	fclose(f);
}

/*
 * The hotbar of the character entering the world. One with no file of
 * its own starts from the hotbar copied with it (hotbar_copy_out()), or
 * from HOTBAR_FILE.
 */
static void hotbar_enter(void)
{
	const char *name = "";
	char key[48], plain[20], path[96];
	int got;

	macro_stop();
	g_hb_moving = -1;
	g_hb_job = 0;
	for (int k = 0; k < g_login.ncharacters; ++k)
		if (g_login.characters[k].id == g_login.character)
			name = g_login.characters[k].name;
	hotbar_key(key, sizeof(key), g_profiles[g_profile].server, name,
		   g_login.character);
	if (g_profiles[g_profile].home[0])
		visit_home_key(key, sizeof(key));
	mkdir(HOTBAR_DIR, 0777);
	snprintf(g_hb_path, sizeof(g_hb_path), HOTBAR_DIR "/%s.cfg", key);
	got = hb_load(&g_hb, g_hb_path);
	if (got > 0)
		return;
	if (got < 0) {
		log_line("hotbar: %s not read, so not kept\n", g_hb_path);
		g_hb_path[0] = 0;
		hb_load(&g_hb, HOTBAR_FILE);
		return;
	}
	hotbar_plain(plain, sizeof(plain), name);
	snprintf(path, sizeof(path), CHARCOPY_DIR "/%s.hotbar", plain);
	got = hb_load(&g_hb, path);
	if (!got)
		got = hb_load(&g_hb, HOTBAR_FILE);
	/* one that would not open is tried again at the next sign-in */
	if (got < 0)
		g_hb_path[0] = 0;
	log_line("hotbar: a new one for %s\n", key);
	hotbar_save();
}

/* our hotbar beside our snapshot (charcopy_save()) */
static void hotbar_copy_out(void)
{
	char plain[20], path[96];

	hotbar_plain(plain, sizeof(plain),
		     g_zone.entity[g_zone.self_index].name);
	snprintf(path, sizeof(path), CHARCOPY_DIR "/%s.hotbar", plain);
	if (!hb_save(&g_hb, path))
		log_line("hotbar: %s not written\n", path);
}

/*
 * The hotbar saved with snapshot from, put onto the offline character
 * just copied onto, as how says (charcopy_import()). Adds what came to
 * the report said.
 */
static void hotbar_copy_in(const char *from, const char *name, u32 id, int how,
			   char *said, size_t n)
{
	struct hotbar *came = calloc(1, sizeof(*came));
	struct hotbar *own = calloc(1, sizeof(*own));
	char key[48], path[96], bak[104];
	size_t at = strlen(said);
	int got = 0, left = 0;

	snprintf(path, sizeof(path), CHARCOPY_DIR "/%s.hotbar", from);
	if (!came || !own || hb_load(came, path) <= 0)
		goto out;
	mkdir(HOTBAR_DIR, 0777);
	hotbar_key(key, sizeof(key), LOCAL_SERVER, name, id);
	snprintf(path, sizeof(path), HOTBAR_DIR "/%s.cfg", key);
	if (how == CHARCOPY_MERGE) {
		got = hb_load(own, path);
		if (!got)
			got = hb_load(own, HOTBAR_FILE);
		if (got >= 0) {
			left = hb_merge(own, came);
			got = hb_save(own, path);
		}
	} else {
		snprintf(bak, sizeof(bak), "%s.bak", path);
		if (how == CHARCOPY_REPLACE && hb_load(own, path) > 0)
			hb_save(own, bak);
		got = hb_save(came, path);
	}
	if (got <= 0)
		snprintf(said + at, n - at, " Its hotbar could not be copied.");
	else if (left)
		snprintf(said + at, n - at,
			 " Its hotbar came too, but %d had no room.", left);
	else
		snprintf(said + at, n - at, " Its hotbar came too.");
out:
	free(came);
	free(own);
}

/* entity i may be picked for a sub-target of kind ("stpc"...) */
static int st_fits(const char *kind, int i)
{
	const struct xi_entity *e = &g_zone.entity[i];
	int party = in_party(i);

	if (!e->seen ||
	    (i != g_zone.self_index &&
	     (distance_to(i) > TARGET_REACH || (!party && !targetable(i)))))
		return 0;
	if (!strcmp(kind, "stpc"))
		return e->is_player || party;
	if (!strcmp(kind, "stpt") || !strcmp(kind, "stal"))
		return party;
	if (!strcmp(kind, "stnpc"))
		return !e->is_player && !party;
	return 1;
}

static float st_distance(int i)
{
	return i == g_zone.self_index ? 0.0f : distance_to(i);
}

static void subtarget_open(const char *kind, const char *what)
{
	g_st_n = 0;
	for (int i = 0; i < XI_ENTITIES; ++i) {
		float d;
		int k;

		if (!st_fits(kind, i))
			continue;
		d = st_distance(i);
		/* nearest first */
		for (k = g_st_n; k > 0; --k) {
			if (k >= ST_MOST || st_distance(g_st_list[k - 1]) <= d)
				break;
			g_st_list[k] = g_st_list[k - 1];
		}
		if (k < ST_MOST)
			g_st_list[k] = i;
		if (g_st_n < ST_MOST)
			++g_st_n;
	}
	if (!g_st_n) {
		say_coloured("Macro: no one to pick.", BAD_COLOUR);
		g_run_st = ST_SKIP;
		return;
	}
	snprintf(g_st_what, sizeof(g_st_what), "%s", what);
	g_st_open = 1;
	g_st_at = 0;
	g_st_was = g_target;
	g_target = g_st_list[0];
	show_health();
}

static void subtarget_pad(u32 down)
{
	int pick = g_st_list[g_st_at];

	if (down & (KEY_DRIGHT | KEY_DDOWN))
		g_st_at = (g_st_at + 1) % g_st_n;
	if (down & (KEY_DLEFT | KEY_DUP))
		g_st_at = (g_st_at + g_st_n - 1) % g_st_n;
	g_target = g_st_list[g_st_at];
	if (down & (KEY_A | KEY_B)) {
		g_run_st = down & KEY_B		     ? ST_SKIP :
			   pick == g_zone.self_index ? -1 :
						       pick;
		g_target = g_st_was;
		g_st_open = 0;
	}
	show_health();
}

static const char *st_name(int t)
{
	return t < 0 ? name_of(g_login.character) :
		       shown_name(&g_zone.entity[t]);
}

static void hud_box(float x, float y, float w, float h, int lit);

/* the picker's line over the top of the top screen */
static void subtarget_draw(void)
{
	int t = g_st_list[g_st_at];
	char text[96];
	float w, x;

	snprintf(text, sizeof(text), "%s  < %s >", g_st_what,
		 st_name(t == g_zone.self_index ? -1 : t));
	w = fmaxf(ui_print_width(text), ui_small_width("A: pick  B: skip")) +
	    24;
	x = (UI_TOP_W - w) / 2;
	hud_box(x, 4, w, 38, 1);
	ui_print(x + 12, 8, text, UI_WHITE);
	ui_print_small(x + 12, 25, "A: pick  B: skip", UI_GREY);
}

/*
 * A macro's target as an entity: "t" the target, "bt" the monster we
 * fight, "me" and "p0" us (-1), "p1" to "p5" the party in the order the
 * D-pad goes through it, "st..." the run's sub-target (ST_ASK while not
 * picked, ST_SKIP when not). -2 for none there.
 */
static int macro_target(const char *t)
{
	int n = 0;

	if (!strncmp(t, "st", 2))
		return g_run < 0	    ? g_target :
		       g_run_st == ST_UNSET ? ST_ASK :
					      g_run_st;
	if (!t[0] || t[0] == 't')
		return g_target;
	if (!strcmp(t, "me") || !strcmp(t, "p0"))
		return -1;
	if (!strcmp(t, "bt")) {
		for (int i = 0; i < XI_ENTITIES; ++i)
			if (g_fought && g_zone.entity[i].seen &&
			    g_zone.entity[i].id == g_fought)
				return i;
		return -2;
	}
	if (t[0] != 'p' || t[1] < '1' || t[1] > '5' || t[2])
		return -2;
	for (int i = 0; i < g_zone.nmembers; ++i) {
		const struct xi_member *p = &g_zone.member[i];

		if (p->id == g_login.character || p->index >= XI_ENTITIES ||
		    !g_zone.entity[p->index].seen ||
		    g_zone.entity[p->index].id != p->id)
			continue;
		if (++n == t[1] - '0')
			return p->index;
	}
	return -2;
}

/* among the ids we know (bits), the one named name in any case; or -1 */
static int known_named(const u8 *bits, int nbits, const struct names *t,
		       u16 names_at, const char *name)
{
	for (int i = 1; i < nbits; ++i)
		if (bit_of(bits, nbits, i) &&
		    !strcasecmp(name_in(t, (u16)(names_at + i)), name))
			return i;
	return -1;
}

/* the first inventory slot of the item named name, or -1 */
static int item_named(const char *name)
{
	for (int i = 1; i < XI_BAG_SLOTS; ++i)
		if (g_zone.bag[0][i].id && g_zone.bag[0][i].count &&
		    !strcasecmp(item_name(g_zone.bag[0][i].id), name))
			return i;
	return -1;
}

/* a sub-target's tag in chat ("stpc" of "Raising <stpc>"), or "" */
static void chat_tag(const char *s, char *tag, size_t size)
{
	const char *a = strstr(s, "<st"), *b = a ? strchr(a, '>') : NULL;

	tag[0] = 0;
	if (a && b && (size_t)(b - a) < size)
		snprintf(tag, size, "%.*s", (int)(b - a - 1), a + 1);
}

/*
 * The manual's Special Commands in chat, the n letters at s: <hp>, <mp>,
 * <hpp>, <mpp>, <tp>, <job>, <mjob>, <sjob>. NULL for another.
 */
static const char *special_token(const char *s, int n)
{
	static char v[32];
	const struct xi_stats *st = &g_zone.stats;
	long mp_max = st->mp_max > 0 ? st->mp_max : 1;

	if (n == 4 && !strncasecmp(s, "<hp>", 4))
		snprintf(v, sizeof(v), "%ld/%ld", our_hp(), (long)st->hp_max);
	else if (n == 4 && !strncasecmp(s, "<mp>", 4))
		snprintf(v, sizeof(v), "%lu/%ld", (unsigned long)g_zone.mp,
			 (long)st->mp_max);
	else if (n == 5 && !strncasecmp(s, "<hpp>", 5))
		snprintf(v, sizeof(v), "%u", g_zone.hpp);
	else if (n == 5 && !strncasecmp(s, "<mpp>", 5))
		snprintf(v, sizeof(v), "%ld", (long)g_zone.mp * 100 / mp_max);
	else if (n == 4 && !strncasecmp(s, "<tp>", 4))
		snprintf(v, sizeof(v), "%lu", (unsigned long)g_zone.tp);
	else if (n == 6 && !strncasecmp(s, "<mjob>", 6))
		snprintf(v, sizeof(v), "%s%u", job_name(st->job), st->level);
	else if (n == 6 && !strncasecmp(s, "<sjob>", 6))
		snprintf(v, sizeof(v), "%s%u", job_name(st->sub_job),
			 st->sub_level);
	else if (n == 5 && !strncasecmp(s, "<job>", 5))
		snprintf(v, sizeof(v), "%s%u/%s%u", job_name(st->job),
			 st->level, job_name(st->sub_job), st->sub_level);
	else
		return NULL;
	return v;
}

/* chat's "<t>", "<me>" and "<st...>" as the names they stand for */
static void chat_names(const char *s, char *out, size_t size)
{
	size_t n = 0;

	while (*s && n + 1 < size) {
		const char *name = NULL, *end = strchr(s, '>');
		int skip = 0;

		if (!strncasecmp(s, "<t>", 3) && g_target >= 0) {
			name = shown_name(&g_zone.entity[g_target]);
			skip = 3;
		} else if (!strncasecmp(s, "<me>", 4)) {
			name = name_of(g_login.character);
			skip = 4;
		} else if (!strncasecmp(s, "<st", 3) && end && g_run_st >= -1) {
			name = st_name(g_run_st);
			skip = (int)(end - s) + 1;
		} else if (*s == '<' && end) {
			name = special_token(s, (int)(end - s) + 1);
			skip = name ? (int)(end - s) + 1 : 0;
		}
		if (!name) {
			out[n++] = *s++;
			continue;
		}
		n += snprintf(out + n, size - n, "%s", name);
		if (n >= size)
			n = size - 1;
		s += skip;
	}
	out[n] = 0;
}

static void macro_say(const struct hb_cmd *c)
{
	char text[160], was[sizeof(g_tell_to)];
	int kind = c->chat;

	chat_names(c->what, text, sizeof(text));
	if (!text[0])
		return;
	/* a line of no command goes where R's would, but never as a tell */
	if (kind < 0)
		kind = say_kind() == 3 ? 0 : say_kind();
	if (kind != 3) {
		say_to(kind, text);
		return;
	}
	snprintf(was, sizeof(was), "%s", g_tell_to);
	snprintf(g_tell_to, sizeof(g_tell_to), "%s", c->tell_to);
	say_to(3, text);
	snprintf(g_tell_to, sizeof(g_tell_to), "%s", was);
}

static void macro_bad(const char *fmt, const char *what)
{
	char line[96];

	snprintf(line, sizeof(line), fmt, what);
	say_coloured(line, BAD_COLOUR);
}

/* one action line of a macro on t: its name found among what we know */
static void macro_act(const struct hb_cmd *c, int t)
{
	static const struct {
		int verb, action;
		u16 names_at, add;
	} how[] = {
		{ HB_CAST, XI_MAGIC, 0, 0 },
		{ HB_JA, XI_JOB_ABILITY, 512, 0 },
		{ HB_PETV, XI_JOB_ABILITY, 1024, 512 },
		{ HB_WS, XI_WEAPON_SKILL, 0, 0 },
	};
	const u8 *bits = c->verb == HB_JA   ? g_zone.job_abilities :
			 c->verb == HB_PETV ? g_zone.pet_abilities :
					      g_zone.weapon_skills;
	int id = -1, k = 0;

	if (c->verb == HB_USE) {
		id = item_named(c->what);
		if (id >= 0)
			item_on(id, t);
	} else {
		while (how[k].verb != c->verb)
			++k;
		if (c->verb == HB_CAST)
			id = known_named(g_zone.spells, 1024, &g_spell_names, 0,
					 c->what);
		else
			id = known_named(bits, 512, &g_ability_names,
					 how[k].names_at, c->what);
		if (id >= 0)
			use_on(how[k].action, (u16)(id + how[k].add), t, t < 0);
	}
	if (id < 0)
		macro_bad("Macro: you have no \"%s\".", c->what);
}

/*
 * /equip's slot words, as the game's, to the equipment slots 0x050
 * numbers (g_slot_name's order)
 */
static const struct {
	const char *word;
	u8 slot;
} g_equip_word[] = {
	{ "main", 0 },	 { "sub", 1 },	  { "range", 2 },
	{ "ranged", 2 }, { "ammo", 3 },	  { "head", 4 },
	{ "body", 5 },	 { "hands", 6 },  { "legs", 7 },
	{ "feet", 8 },	 { "neck", 9 },	  { "waist", 10 },
	{ "ear1", 11 },	 { "lear", 11 },  { "left_ear", 11 },
	{ "ear2", 12 },	 { "rear", 12 },  { "right_ear", 12 },
	{ "ring1", 13 }, { "lring", 13 }, { "left_ring", 13 },
	{ "ring2", 14 }, { "rring", 14 }, { "right_ring", 14 },
	{ "back", 15 },
};

/* /equip: the named gear from the inventory or a wardrobe */
static void macro_equip(const struct hb_cmd *c)
{
	int to = -1;

	for (u32 k = 0; k < ARRAY_SIZE(g_equip_word); ++k)
		if (!strcmp(c->slot, g_equip_word[k].word))
			to = g_equip_word[k].slot;
	if (to < 0) {
		macro_bad("Macro: no slot \"%s\".", c->slot);
		return;
	}
	for (u32 b = 0; b < ARRAY_SIZE(g_gear_bags); ++b)
		for (int i = 1; i < XI_BAG_SLOTS; ++i) {
			u16 id = g_zone.bag[g_gear_bags[b]][i].id;

			if (id && !strcasecmp(item_name(id), c->what)) {
				xi_zone_equip(&g_zone, g_gear_bags[b], i, to);
				log_line("macro: equip %d from %u/%d\n", to,
					 g_gear_bags[b], i);
				return;
			}
		}
	macro_bad("You have no %s.", c->what);
}

/* /recast: how long till a spell or ability can be used, to the log */
static void macro_recast(const char *name)
{
	int id = known_named(g_zone.spells, 1024, &g_spell_names, 0, name);
	char line[96];
	u32 wait = 0;

	if (id >= 0) {
		wait = spell_wait((u16)id);
	} else {
		id = known_named(g_zone.job_abilities, 512, &g_ability_names,
				 512, name);
		if (id >= 0)
			wait = ability_wait((u16)id);
	}
	if (id < 0) {
		id = known_named(g_zone.pet_abilities, 512, &g_ability_names,
				 1024, name);
		if (id >= 0)
			wait = ability_wait((u16)(id + 512));
	}
	if (id < 0) {
		macro_bad("Macro: you have no \"%s\".", name);
		return;
	}
	if (wait)
		snprintf(line, sizeof(line), "%s: %lu:%02lu", name,
			 (unsigned long)(wait / 60000),
			 (unsigned long)(wait / 1000 % 60));
	else
		snprintf(line, sizeof(line), "%s: ready", name);
	say_long(line);
}

/* /assist: the monster that one (t, -1 us) has claimed, as our target */
static void macro_assist(int t)
{
	u32 id = t < 0 ? g_login.character : g_zone.entity[t].id;

	for (int i = 0; i < XI_ENTITIES; ++i)
		if (monster(i) && g_zone.entity[i].seen &&
		    g_zone.entity[i].claim == id) {
			g_target = i;
			show_health();
			return;
		}
	say_coloured("Nothing to assist.", BAD_COLOUR);
}

/* /heal: rest (mode 1), stand (2), or the other of what we do (0) */
static void macro_heal(int mode)
{
	const struct xi_entity *self =
		g_zone.self_index < XI_ENTITIES ?
			&g_zone.entity[g_zone.self_index] :
			NULL;
	int resting = self && self->status == RESTING;

	if (mode == 1 || (!mode && !resting))
		xi_zone_rest(&g_zone);
	else if (resting)
		xi_zone_stand(&g_zone);
}

/* /targetnpc (players 0) or /targetpc (1): the nearest one as target */
static void macro_nearest(int players)
{
	int best = -1;
	float d = 1e30f;

	for (int i = 0; i < XI_ENTITIES; ++i) {
		if (!targetable(i) || !g_zone.entity[i].is_player != !players)
			continue;
		if (distance_to(i) < d) {
			d = distance_to(i);
			best = i;
		}
	}
	if (best < 0) {
		say_coloured("Nothing near to target.", BAD_COLOUR);
		return;
	}
	g_target = best;
	show_health();
}

/* /macro book N or set N: our preset N, the nearest thing we have */
static void macro_book(int n)
{
	char line[64];

	if (n < 1 || n > g_hb.npresets) {
		macro_bad("Macro: no preset %s.", n < 1 ? "0" : "that far");
		return;
	}
	g_hb.current = n - 1;
	hotbar_save();
	snprintf(line, sizeof(line), "Hotbar: %s.", g_hb.preset[n - 1].name);
	say_long(line);
}

/*
 * A macro's line done: how long to wait before the next. A line that
 * meets a sub-target not yet picked opens the picker and is done again
 * once it shuts.
 */
static u32 macro_line(const char *text)
{
	struct hb_cmd c;
	char tag[16];
	int t;

	hb_parse(text, &c);
	snprintf(tag, sizeof(tag), "%s", c.target);
	if (c.verb == HB_SAY)
		chat_tag(c.what, tag, sizeof(tag));
	t = macro_target(tag);
	if (t == ST_ASK) {
		subtarget_open(tag, c.verb == HB_SAY ? "Say to" : c.what);
		return 0;
	}
	if (t == ST_SKIP)
		return c.ms;
	switch (c.verb) {
	case HB_NONE:
	case HB_WAIT:
		break;
	case HB_BAD:
		macro_bad("Macro: no command /%s.", c.what);
		break;
	case HB_ECHO:
		say_long(c.what);
		break;
	case HB_SAY:
		macro_say(&c);
		break;
	case HB_TARGET:
	case HB_ATTACK:
		if (t >= 0)
			g_target = t;
		else if (t == -1 && c.verb == HB_TARGET)
			g_target = g_zone.self_index;
		if (c.verb == HB_ATTACK)
			fight(!g_engaged);
		show_health();
		break;
	case HB_EQUIP:
		macro_equip(&c);
		break;
	case HB_RECAST:
		macro_recast(c.what);
		break;
	case HB_CHECK:
		if (t >= 0 && t != g_zone.self_index)
			xi_zone_check(&g_zone, g_zone.entity[t].id, (u16)t);
		else
			say_coloured("Macro: nothing to check.", BAD_COLOUR);
		break;
	case HB_FOLLOW:
		if (t >= 0 && t != g_zone.self_index) {
			g_follow_i = t;
			g_follow_id = g_zone.entity[t].id;
		}
		break;
	case HB_ASSIST:
		if (t >= -1)
			macro_assist(t);
		break;
	case HB_BOOK:
		macro_book(c.number);
		break;
	case HB_EMOTE:
		if (t >= 0)
			xi_zone_emote(&g_zone, g_zone.entity[t].id, (u16)t,
				      (u8)c.number, 0);
		else
			xi_zone_emote(&g_zone, g_login.character,
				      g_zone.self_index, (u8)c.number, 0);
		break;
	case HB_HEAL:
		macro_heal(c.number);
		break;
	case HB_LOCKON:
		g_lock = c.number ? c.number == 1 : !g_lock;
		if (g_target < 0)
			g_lock = 0;
		g_tab_dirty = 1;
		break;
	case HB_ATTACKOFF:
		if (g_engaged)
			fight(0);
		break;
	case HB_RANGED:
		shoot(t >= 0 ? t : g_target);
		break;
	case HB_SEARCH:
		search_players(c.what);
		break;
	case HB_MOUNT:
		mount_named(c.what);
		break;
	case HB_SITCHAIR:
		if (c.number < 0)
			xi_zone_sitchair(&g_zone, 2, 0);
		else if (c.number < CHAIRS)
			xi_zone_sitchair(&g_zone, 0, (u8)c.number);
		else
			macro_bad("Macro: no chair %s.", "that far");
		break;
	case HB_DISMOUNT:
	case HB_DIG:
		xi_zone_act(&g_zone, g_login.character, g_zone.self_index,
			    c.verb == HB_DIG ? XI_DIG : XI_DISMOUNT);
		break;
	case HB_BLACKLIST:
		blacklist_command(c.what);
		break;
	case HB_LSMES:
		if (c.what[0])
			xi_zone_lsmes_set(&g_zone, c.what);
		else
			xi_zone_lsmes_get(&g_zone);
		break;
	case HB_FISH:
		fish_try_cast();
		break;
	case HB_MAP:
		set_tab(TAB_MAP);
		break;
	case HB_NEAREST:
		macro_nearest(c.number);
		break;
	default:
		if (t == -2)
			macro_bad("Macro: no <%s> to target.", c.target);
		else
			macro_act(&c, t);
		break;
	}
	return c.ms;
}

/* each frame: the running macro's lines that are due */
static void macro_tick(void)
{
	u64 now = osGetTime();
	u32 ms;

	while (g_run >= 0 && !g_st_open && now >= g_run_at) {
		if (g_run >= g_hb.nmacros || g_run_line >= HB_LINES ||
		    g_zone.zone != g_run_zone) {
			macro_stop();
			return;
		}
		ms = macro_line(g_hb.macro[g_run].line[g_run_line]);
		if (g_st_open)
			return;
		++g_run_line;
		g_run_at = now + ms;
	}
}

/* a job come in: the preset linked to it, if the current one is not */
static void hotbar_job(void)
{
	u8 job = g_zone.stats.job;
	char line[64];

	if (job == g_hb_job)
		return;
	g_hb_job = job;
	if (!job || g_hb.preset[g_hb.current].job == job)
		return;
	for (int k = 0; k < g_hb.npresets; ++k)
		if (g_hb.preset[k].job == job) {
			g_hb.current = k;
			hotbar_save();
			snprintf(line, sizeof(line), "Hotbar: %s.",
				 g_hb.preset[k].name);
			say_long(line);
			return;
		}
}

static void show_shop(void);
static void show_bags(void);
static void show_mog(void);

static int page_is_open(void)
{
	/* Find's keyboard is over the map, not a page over it */
	return g_hp_page || g_main || g_menu || g_ev_page || g_shop || g_bags ||
	       g_mog || (kb_is_open() && !g_wf) || ev_state() != EV_OFF ||
	       g_trade_prompt || g_invite_prompt || g_res_prompt || g_pf_prompt;
}

/*
 * A page opened over the Map tab: the map shuts and the page is made
 * again on the bottom screen. The game's map is drawn on a picture of
 * its own (UI_MAP), and a page made while it showed was made there.
 */
static void leave_map_for_page(void)
{
	set_tab(g_last_tab == TAB_DEBUG ? TAB_MAIN : g_last_tab);
	ui_screen(UI_BOTTOM);
	if (g_main)
		show_main();
	else if (g_menu)
		show_menu();
	else if (g_hp_page)
		show_hp();
	else if (g_ev_page)
		show_ev_page();
	else if (g_shop)
		show_shop();
	else if (g_bags)
		show_bags();
	else if (g_mog)
		show_mog();
	else
		g_tab_dirty = 1;
}

/*
 * The macro library (tools/macros3ds.py's macrolib.txt), read at the
 * start. Its pages: a grid of jobs (the Hotbar page's Library tab), a
 * job's macros, then one to read. A macro is used by being copied among
 * ours.
 */
#define LIB_BASICS 23 /* the grid's last cell: Commands, by type */
#define LIB_CMD 24 /* a command's job: LIB_CMD and its type */
#define CMD_TYPES 6
/* the manual's command types (Commands > Command Types) */
enum { CMD_SYSTEM, CMD_MENU, CMD_CHAT, CMD_BATTLE, CMD_EMOTE, CMD_SPECIAL };
static const char *const g_cmd_type[CMD_TYPES] = {
	"System", "Main Menu", "Chat", "Battle", "Emote", "Special",
};
static int lib_count(int job);
static struct hb_lib g_lib[HB_LIB_MOST];
static int g_nlib, g_lib_job, g_lib_at;
static u16 g_lib_rows[HB_LIB_MOST];
static int g_nlib_rows;

/* the library macro the page shows or its cursor is on, or -1 */
static int lib_shown(void)
{
	if (g_main == MAIN_LIB_TEXT)
		return g_lib_at;
	if (g_main == MAIN_LIB_JOB && g_main_at < g_nlib_rows)
		return g_lib_rows[g_main_at];
	return -1;
}

/* what the page open offers to set a slot to: HB_EMPTY for nothing */
static struct hb_slot bind_source(void)
{
	struct hb_slot s = menu_slot();
	u8 slots[XI_BAG_SLOTS];

	if (g_main == MAIN_ITEMS && g_main_at < inventory(slots)) {
		s.kind = HB_ITEM;
		s.id = g_zone.bag[0][slots[g_main_at]].id;
	} else if (g_main == MAIN_HOTBAR && g_hb_tab == HB_TAB_MACROS &&
		   g_main_at < g_hb.nmacros) {
		s.kind = HB_MACRO;
		s.id = (u16)g_main_at;
	} else if (lib_shown() >= 0) {
		int k = hb_macro_from_lib(&g_hb, &g_lib[lib_shown()]);

		if (k >= 0) {
			hotbar_save();
			s.kind = HB_MACRO;
			s.id = (u16)k;
		}
	}
	return s;
}

/*
 * Whether the page open lists what can go in a slot, whichever row its
 * cursor is on. bind_source() is no test: it copies a library macro.
 */
static int bind_page(void)
{
	if (g_main)
		return (g_main == MAIN_ITEMS && g_drop_slot < 0) ||
		       (g_main == MAIN_HOTBAR && g_hb_tab == HB_TAB_MACROS) ||
		       g_main == MAIN_LIB_JOB || g_main == MAIN_LIB_TEXT;
	return g_menu && !choosing_kind() &&
	       (g_menu_list == DO_MAGIC || g_menu_list == DO_SKILL ||
		g_menu_list == DO_ABILITY);
}

/*
 * A button pressed with a layer held: the slot used, or set from the
 * page open. 1 when the buttons were the hotbar's.
 */
static int hotbar_press(u32 down)
{
	int slot = hb_button_slot(down);
	struct hb_slot s;
	char line[80];

	if (slot < 0)
		return 0;
	s = bind_source();
	if (s.kind) {
		*hb_slot(&g_hb, g_hb_layer, slot) = s;
		hotbar_save();
		snprintf(line, sizeof(line), "%s set to %s+%s.", slot_name(&s),
			 keys_named(hb_layer_name(g_hb_layer)),
			 hb_button_name(slot));
		say_long(line);
		effect(EFFECT_CONFIRM);
		if (g_main)
			show_main();
		return 1;
	}
	if (!page_is_open())
		slot_use(hb_slot(&g_hb, g_hb_layer, slot), g_target, 0);
	return 1;
}

/*
 * The Hotbar page (Main Menu): Bars, one layer's eight slots, to move
 * and empty; Macros, to write and delete, and set with a layer held;
 * Presets, to load, copy, link to a job and delete. SELECT goes through
 * them.
 */
static const char *const hb_tab_name[HB_TABS] = { "Bars", "Macros", "Presets",
						  "Library" };

static int hotbar_rows(void)
{
	return g_main == MAIN_LINE	  ? lb_rows() :
	       g_main == MAIN_LIB_TYPES	  ? CMD_TYPES :
	       g_main == MAIN_LIB_JOB	  ? g_nlib_rows :
	       g_main == MAIN_LIB_TEXT	  ? 0 :
	       g_hb_tab == HB_TAB_LIBRARY ? 0 :
	       g_main == MAIN_MACRO	  ? HB_LINES + 2 :
	       g_hb_tab == HB_TAB_BARS	  ? HB_SLOTS :
	       g_hb_tab == HB_TAB_MACROS  ? g_hb.nmacros + 1 :
					    g_hb.npresets + 1;
}

static const char *const hb_kind_name[HB_KINDS] = {
	"", "Magic", "Ability", "Pet", "Weapon skill", "Item", "Macro",
};

static void hotbar_row(int k, struct row *r)
{
	struct hb_preset *p = &g_hb.preset[k < g_hb.npresets ? k : 0];

	if (g_main == MAIN_LIB_TYPES) {
		snprintf(r->left, sizeof(r->left), "%s", g_cmd_type[k]);
		snprintf(r->right, sizeof(r->right), "%d",
			 lib_count(LIB_CMD + k));
		return;
	}
	if (g_main == MAIN_LIB_JOB) {
		const struct hb_lib *l = &g_lib[g_lib_rows[k]];
		int lines = 0;

		for (int i = 0; i < HB_LINES; ++i)
			lines += !!l->line[i][0];
		snprintf(r->left, sizeof(r->left), "%s", l->title);
		snprintf(r->right, sizeof(r->right), "%s",
			 hb_macro_has_lib(&g_hb, l) >= 0 ? "added" : "");
		if (!r->right[0])
			snprintf(r->right, sizeof(r->right), "%d lines", lines);
		r->job = (u8)(l->job >= LIB_BASICS ? 1 : l->job + 1);
		return;
	}
	if (g_main == MAIN_MACRO) {
		struct hb_macro *m = &g_hb.macro[g_hb_edit];

		if (k == 0)
			snprintf(r->left, sizeof(r->left), "Name: %s", m->name);
		else if (k <= HB_LINES)
			snprintf(r->left, sizeof(r->left), "%d %s", k,
				 m->line[k - 1]);
		else
			snprintf(r->left, sizeof(r->left), "Run it");
		return;
	}
	if (g_hb_tab == HB_TAB_BARS) {
		struct hb_slot *s = hb_slot(&g_hb, g_hb_bar, k);

		snprintf(r->left, sizeof(r->left), "%-5s %s", hb_button_name(k),
			 s->kind ? slot_name(s) : "-");
		snprintf(r->right, sizeof(r->right), "%s",
			 hb_kind_name[s->kind < HB_KINDS ? s->kind : 0]);
		if (s->kind == HB_ITEM)
			r->icon = s->id;
		if (k == g_hb_moving && g_hb_bar == g_hb_moving_bar)
			r->colour = UI_GOLD;
		return;
	}
	if (g_hb_tab == HB_TAB_MACROS) {
		if (k < g_hb.nmacros) {
			snprintf(r->left, sizeof(r->left), "%s",
				 g_hb.macro[k].name);
			snprintf(r->right, sizeof(r->right), "%s",
				 g_hb.macro[k].line[0]);
			r->job = g_hb.macro[k].icon;
		} else {
			snprintf(r->left, sizeof(r->left), "New macro");
			r->colour = UI_GREY;
		}
		return;
	}
	if (k >= g_hb.npresets) {
		snprintf(r->left, sizeof(r->left), "New, a copy of this one");
		r->colour = UI_GREY;
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s%s",
		 k == g_hb.current ? "* " : "", p->name);
	snprintf(r->right, sizeof(r->right), "< %s >",
		 p->job ? job_name(p->job) : "any job");
	if (p->job)
		r->job = (u8)(p->job + 1);
}

/*
 * The line builder (Y on a macro's line): what the line does, then
 * which spell, ability, item or gear (from what we know and hold), then
 * on whom. Lines typed this way always parse.
 */
static int g_lb_line, g_lb_step, g_lb_cmd;
/* a name, or chat short enough to leave room for its command */
static char g_lb_name[48];

/* the library's jobs, a grid of their icons: cell n job n, 0 for all */
#define LIB_COLS 6
#define LIB_CELLS 24
#define LIB_X 10
#define LIB_Y 30
#define LIB_W 50
#define LIB_H 46

static int lib_count(int job)
{
	int n = 0;

	for (int i = 0; i < g_nlib; ++i)
		n += g_lib[i].job == job;
	return n;
}

static void page_lib_grid(void)
{
	char corner[24], name[12];

	snprintf(corner, sizeof(corner), "%d macros", g_nlib);
	backdrop("Hotbar: Library", corner);
	for (int j = 0; j < LIB_CELLS; ++j) {
		float x = LIB_X + j % LIB_COLS * LIB_W;
		float y = LIB_Y + j / LIB_COLS * LIB_H;
		int lit = j == g_lib_job, n = lib_count(j);

		for (int t = 0; j == LIB_BASICS && t < CMD_TYPES; ++t)
			n += lib_count(LIB_CMD + t);

		ui_frame(x, y, LIB_W - 2, LIB_H - 2, 1.0f, lit);
		if (lit)
			ui_fill(x + 3, y + 3, x + LIB_W - 5, y + LIB_H - 5,
				LIT);
		job_icon(j == LIB_BASICS ? 0 : j, x + (LIB_W - 2 - 32) / 2,
			 y + 2, 32);
		snprintf(name, sizeof(name), "%s",
			 j == LIB_BASICS ? "Commands" :
			 j		 ? job_name((u8)j) :
					   "All");
		ui_print_small(x + (LIB_W - 2 - ui_small_width(name)) / 2,
			       y + 31, name,
			       lit ? UI_GOLD :
			       n   ? UI_WHITE :
				     UI_GREY);
	}
	ui_print(12, 218, "A: open  SELECT: tab  B: back", UI_GREY);
	ui_show(1);
}

/* the job's own macros: those any job can use are under All alone */
static void lib_list(int job)
{
	g_nlib_rows = 0;
	for (int i = 0; i < g_nlib; ++i)
		if (g_lib[i].job == job)
			g_lib_rows[g_nlib_rows++] = (u16)i;
}

static void page_lib_text(void)
{
	const struct hb_lib *l = &g_lib[g_lib_at];
	int start[6], len[6], rows = wrap(l->desc, LIST_W - 24, start, len, 6);
	float y = LIST_Y + 6;
	char part[sizeof(l->desc)];

	backdrop(l->title, "");
	job_icon(l->job >= LIB_BASICS ? 0 : l->job, UI_W - 12 - 20, 4, 20);
	ui_frame(LIST_X, LIST_Y, LIST_W, PAGE_ROWS * ROW_H + 8, 1.0f, 1);
	for (int i = 0; i < rows; ++i, y += 13) {
		snprintf(part, sizeof(part), "%.*s", len[i],
			 l->desc + start[i]);
		ui_print_small(LIST_X + 10, y, part, UI_WHITE);
	}
	y += 6;
	for (int i = 0; i < HB_LINES; ++i)
		if (l->line[i][0]) {
			ui_print(LIST_X + 16, y, l->line[i], UI_GOLD);
			y += 17;
		}
	ui_print(12, 218, keys_named("Y: add  ZL/ZR/R+button: set  B: back"),
		 UI_GREY);
	ui_show(1);
}

/*
 * Commands: macros of one line for the game's text commands, by the
 * manual's command types (Commands > Command Types), as the runner does
 * them. Kept in the library under job LIB_CMD + their type.
 */
static const struct {
	u8 type;
	const char *title, *desc, *line;
} g_commands[] = {
	{ CMD_SYSTEM, "Lock on",
	  "Holds the camera on the target. Again to let go.", "/lockon" },
	{ CMD_SYSTEM, "Follow",
	  "Walks after the target. Push the stick to stop.", "/follow <t>" },
	{ CMD_SYSTEM, "Echo", "A line in your own log, seen by you alone.",
	  "/echo Ready." },
	{ CMD_SYSTEM, "Take off weapon", "Takes off what is in the main hand.",
	  "/equip main" },
	{ CMD_SYSTEM, "Macro set 1", "Changes to your first hotbar preset.",
	  "/macro set 1" },
	{ CMD_MENU, "Map", "Opens the map.", "/map" },
	{ CMD_MENU, "Use an item", "Uses an item on yourself. Change its name.",
	  "/item \"Potion\" <me>" },
	{ CMD_CHAT, "Say", "Said to those near.", "/say Hello!" },
	{ CMD_CHAT, "Shout", "Said to the whole area.", "/shout Hello!" },
	{ CMD_CHAT, "Yell", "Said to the town's yell channel.",
	  "/yell Hello!" },
	{ CMD_CHAT, "Tell", "Said to one player. Change the name.",
	  "/tell Name Hello!" },
	{ CMD_CHAT, "Party", "Said to the party.", "/party Hello!" },
	{ CMD_CHAT, "Linkshell", "Said to the linkshell.",
	  "/linkshell Hello!" },
	{ CMD_CHAT, "Linkshell 2", "Said to the second linkshell.",
	  "/linkshell2 Hello!" },
	{ CMD_BATTLE, "Attack", "Fights the target, or lets go of the fight.",
	  "/attack <t>" },
	{ CMD_BATTLE, "Stop attacking", "Lets go of the fight.", "/attackoff" },
	{ CMD_BATTLE, "Check", "How strong the target is, in the log.",
	  "/check <t>" },
	{ CMD_BATTLE, "Assist", "Targets what party member 1 fights.",
	  "/assist <p1>" },
	{ CMD_BATTLE, "Target me", "Targets yourself.", "/target <me>" },
	{ CMD_BATTLE, "Target my foe", "Targets the monster you fight.",
	  "/target <bt>" },
	{ CMD_BATTLE, "Pick a member", "Picks a party member as the target.",
	  "/target <stpt>" },
	{ CMD_BATTLE, "Pick a player", "Picks any player near as the target.",
	  "/target <stpc>" },
	{ CMD_BATTLE, "Nearest monster", "Targets the nearest monster or NPC.",
	  "/targetnpc" },
	{ CMD_BATTLE, "Nearest player", "Targets the nearest player.",
	  "/targetpc" },
	{ CMD_BATTLE, "Magic", "Casts a spell. Change the name to yours.",
	  "/ma \"Cure\" <stpt>" },
	{ CMD_BATTLE, "Job ability", "Uses a job ability. Change the name.",
	  "/ja \"Provoke\" <t>" },
	{ CMD_BATTLE, "Weapon skill", "Uses a weapon skill. Change the name.",
	  "/ws \"Fast Blade\" <t>" },
	{ CMD_BATTLE, "Pet", "Gives your pet a command.",
	  "/pet \"Fight\" <t>" },
	{ CMD_BATTLE, "Recast", "How long till it can be used again.",
	  "/recast \"Provoke\"" },
	{ CMD_BATTLE, "Heal", "Kneels to rest. Again, or moving, to stand.",
	  "/heal" },
	{ CMD_EMOTE, "Point", "Points at the target.", "/point <t>" },
	{ CMD_EMOTE, "Bow", "Bows.", "/bow <t>" },
	{ CMD_EMOTE, "Salute", "Your nation's salute.", "/salute" },
	{ CMD_EMOTE, "Kneel", "Kneels as a show of respect.", "/kneel" },
	{ CMD_EMOTE, "Laugh", "A hearty laugh.", "/laugh" },
	{ CMD_EMOTE, "Cry", "Breaks into tears.", "/cry" },
	{ CMD_EMOTE, "No", "Shows disapproval.", "/no" },
	{ CMD_EMOTE, "Yes", "Nods once.", "/yes" },
	{ CMD_EMOTE, "Wave", "Waves.", "/wave <t>" },
	{ CMD_EMOTE, "Goodbye", "Waves goodbye.", "/goodbye <t>" },
	{ CMD_EMOTE, "Welcome", "Shows welcome.", "/welcome <t>" },
	{ CMD_EMOTE, "Joy", "Shows happiness.", "/joy" },
	{ CMD_EMOTE, "Cheer", "Cheers someone on.", "/cheer <t>" },
	{ CMD_EMOTE, "Clap", "Applauds.", "/clap" },
	{ CMD_EMOTE, "Praise", "Praises someone.", "/praise <t>" },
	{ CMD_EMOTE, "Smile", "Smiles.", "/smile" },
	{ CMD_EMOTE, "Poke", "Pokes the target twice.", "/poke <t>" },
	{ CMD_EMOTE, "Slap", "Slaps the target.", "/slap <t>" },
	{ CMD_EMOTE, "Stagger", "Staggers for a moment.", "/stagger" },
	{ CMD_EMOTE, "Sigh", "Sighs.", "/sigh" },
	{ CMD_EMOTE, "Comfort", "Comforts someone.", "/comfort <t>" },
	{ CMD_EMOTE, "Surprised", "Acts surprised.", "/surprised" },
	{ CMD_EMOTE, "Amazed", "Looks amazed.", "/amazed" },
	{ CMD_EMOTE, "Stare", "Stares at the target.", "/stare <t>" },
	{ CMD_EMOTE, "Blush", "Goes red in the face.", "/blush" },
	{ CMD_EMOTE, "Angry", "Gets upset.", "/angry" },
	{ CMD_EMOTE, "Disgusted", "Shows disgust.", "/disgusted" },
	{ CMD_EMOTE, "Muted", "Keeps quiet.", "/muted" },
	{ CMD_EMOTE, "Doze", "Dozes off.", "/doze" },
	{ CMD_EMOTE, "Panic", "Panics.", "/panic" },
	{ CMD_EMOTE, "Grin", "A little grin.", "/grin" },
	{ CMD_EMOTE, "Dance", "Dances.", "/dance" },
	{ CMD_EMOTE, "Think", "Stops to think.", "/think" },
	{ CMD_EMOTE, "Fume", "Stomps with rage.", "/fume" },
	{ CMD_EMOTE, "Doubt", "Doubts someone.", "/doubt <t>" },
	{ CMD_EMOTE, "Sulk", "Sulks.", "/sulk" },
	{ CMD_EMOTE, "Psych", "Gets psyched up.", "/psych" },
	{ CMD_EMOTE, "Huh", "Looks confused.", "/huh" },
	{ CMD_EMOTE, "Shocked", "Looks shocked.", "/shocked" },
	{ CMD_EMOTE, "Hurray", "Raises the weapon with a cry.", "/hurray" },
	{ CMD_EMOTE, "Toss", "Tosses something.", "/toss" },
	{ CMD_EMOTE, "Samba", "A passionate samba.", "/dance1" },
	{ CMD_EMOTE, "Waltz", "An elegant waltz.", "/dance2" },
	{ CMD_EMOTE, "Spectral Jig", "The Spectral Jig.", "/dance3" },
	{ CMD_EMOTE, "Chocobo Jig", "The Chocobo Jig.", "/dance4" },
	{ CMD_SPECIAL, "HP to party",
	  "<hp> and <hpp>: your HP, and in percent.", "/p HP <hp> (<hpp>%)" },
	{ CMD_SPECIAL, "MP to party",
	  "<mp> and <mpp>: your MP, and in percent.", "/p MP <mp> (<mpp>%)" },
	{ CMD_SPECIAL, "TP to party", "<tp>: your TP.", "/p TP <tp>" },
	{ CMD_SPECIAL, "Job to party",
	  "<job>: both jobs and levels; <mjob>, <sjob> one.",
	  "/p I am <job>." },
	{ CMD_SPECIAL, "Wait",
	  "<wait N> at a line's end: N seconds till the next.",
	  "/echo Wait two seconds. <wait 2>" },
};

static void lib_commands(void)
{
	for (u32 k = 0; k < ARRAY_SIZE(g_commands) && g_nlib < HB_LIB_MOST;
	     ++k) {
		struct hb_lib *l = &g_lib[g_nlib++];

		memset(l, 0, sizeof(*l));
		l->job = (u8)(LIB_CMD + g_commands[k].type);
		snprintf(l->title, sizeof(l->title), "%s", g_commands[k].title);
		snprintf(l->desc, sizeof(l->desc), "%s", g_commands[k].desc);
		snprintf(l->line[0], HB_LINE, "%s", g_commands[k].line);
	}
}

static void lib_add(int i)
{
	char line[64];

	if (hb_macro_from_lib(&g_hb, &g_lib[i]) < 0) {
		say_coloured("No room for more macros.", BAD_COLOUR);
		return;
	}
	hotbar_save();
	snprintf(line, sizeof(line), "%s added to your macros.",
		 g_lib[i].title);
	say_long(line);
	effect(EFFECT_CONFIRM);
}

static void lib_open(int job)
{
	/* Commands: their types first */
	if (job == LIB_BASICS) {
		g_lib_job = job;
		page_leave();
		page_enter(MAIN_LIB_TYPES);
		return;
	}
	if (!lib_count(job))
		return;
	g_lib_job = job;
	lib_list(job);
	page_leave();
	page_enter(MAIN_LIB_JOB);
	g_main_at = g_main_top = 0;
}

static void lib_grid_pad(u32 down)
{
	int col = g_lib_job % LIB_COLS, row = g_lib_job / LIB_COLS;
	int rows = (LIB_CELLS + LIB_COLS - 1) / LIB_COLS;

	if (down & KEY_DLEFT)
		col = (col + LIB_COLS - 1) % LIB_COLS;
	if (down & KEY_DRIGHT)
		col = (col + 1) % LIB_COLS;
	if (down & KEY_DUP)
		row = (row + rows - 1) % rows;
	if (down & KEY_DDOWN)
		row = (row + 1) % rows;
	g_lib_job = row * LIB_COLS + col;
	if (g_lib_job >= LIB_CELLS)
		g_lib_job = LIB_CELLS - 1;
	if (down & KEY_A)
		lib_open(g_lib_job);
}

/* the grid touched: the job under it, opened when touched again */
static void lib_touch(int px, int py)
{
	int col = (px - LIB_X) / LIB_W, row = (py - LIB_Y) / LIB_H;
	int j = row * LIB_COLS + col;

	if (px < LIB_X || py < LIB_Y || col >= LIB_COLS || j >= LIB_CELLS)
		return;
	if (j == g_lib_job)
		lib_open(j);
	else
		g_lib_job = j;
	show_main();
}

/* the Commands' types: A opens one's commands, B the grid again */
static void lib_types_pad(u32 down)
{
	if (down & KEY_B) {
		page_leave();
		page_enter(MAIN_HOTBAR);
	} else if (down & KEY_A && g_main_at < CMD_TYPES) {
		g_lib_job = LIB_CMD + g_main_at;
		lib_list(g_lib_job);
		page_leave();
		page_enter(MAIN_LIB_JOB);
		g_main_at = g_main_top = 0;
	}
}

/* B, A and Y on a job's macros and on one macro */
static void lib_pad(u32 down)
{
	int i = lib_shown();

	if (down & KEY_B) {
		page_leave();
		page_enter(g_main == MAIN_LIB_TEXT ? MAIN_LIB_JOB :
			   g_lib_job >= LIB_CMD	   ? MAIN_LIB_TYPES :
						     MAIN_HOTBAR);
	} else if (down & KEY_Y && i >= 0) {
		lib_add(i);
	} else if (down & KEY_A && g_main == MAIN_LIB_JOB && i >= 0) {
		g_lib_at = i;
		page_leave();
		page_enter(MAIN_LIB_TEXT);
	}
}

static void page_hotbar(void)
{
	char title[40], corner[24];
	const char *keys;

	if (g_main == MAIN_LIB_TEXT) {
		page_lib_text();
		return;
	}
	if (g_main == MAIN_LINE) {
		snprintf(title, sizeof(title), "Line %d: %s", g_lb_line + 1,
			 g_lb_step == 0 ? "what it does" :
			 g_lb_step == 1 ? "which" :
					  "on whom");
		page_list(title, "", hotbar_rows(), g_main_at, g_main_top,
			  lb_row, "None known.", "A: choose  B: back");
		return;
	}
	if (g_main == MAIN_LIB_TYPES) {
		page_list("Library: Commands", "", CMD_TYPES, g_main_at,
			  g_main_top, hotbar_row, "", "A: open  B: back");
		return;
	}
	if (g_main == MAIN_LIB_JOB) {
		snprintf(title, sizeof(title), "Library: %s",
			 g_lib_job >= LIB_CMD ?
				 g_cmd_type[(g_lib_job - LIB_CMD) % CMD_TYPES] :
			 g_lib_job ? job_name((u8)g_lib_job) :
				     "All jobs");
		page_list(title, "", hotbar_rows(), g_main_at, g_main_top,
			  hotbar_row, "None.",
			  "A: read  Y: add  ZL/ZR/R+: set  B: back");
		job_icon(g_lib_job >= LIB_BASICS ? 0 : g_lib_job,
			 UI_W - 12 - 20, 4, 20);
		return;
	}
	if (g_hb_tab == HB_TAB_LIBRARY) {
		page_lib_grid();
		return;
	}

	if (g_main == MAIN_MACRO) {
		snprintf(title, sizeof(title), "Macro: %s",
			 g_hb.macro[g_hb_edit].name);
		page_list(title, "", hotbar_rows(), g_main_at, g_main_top,
			  hotbar_row, "",
			  "A: type  Y: build from lists  B: back");
		return;
	}
	snprintf(title, sizeof(title), "Hotbar: %s", hb_tab_name[g_hb_tab]);
	corner[0] = 0;
	if (g_hb_tab == HB_TAB_BARS)
		snprintf(corner, sizeof(corner), "< %s >",
			 keys_named(hb_layer_name(g_hb_bar)));
	else if (g_hb_tab == HB_TAB_PRESETS)
		snprintf(corner, sizeof(corner), "%d of %d", g_hb.npresets,
			 HB_PRESETS);
	else
		snprintf(corner, sizeof(corner), "%d of %d", g_hb.nmacros,
			 HB_MACROS);
	keys = g_hb_tab == HB_TAB_BARS ?
		       g_hb_moving < 0 ?
		       "A: move  Y: empty  L/R: bar  SELECT: tab" :
		       "A: put it here  L/R: bar  SELECT: tab" :
	       g_hb_tab == HB_TAB_MACROS ?
		       "A: edit  Y: del  ZL/ZR/R: set  SELECT: tab" :
		       "A: load or name  Y: delete  Left/Right: job";
	page_list(title, corner, hotbar_rows(), g_main_at, g_main_top,
		  hotbar_row, "", keys);
}

/* the system keyboard for a name or a macro line: 1 when one was typed */
static int type_text(const char *hint, char *text, size_t size)
{
	SwkbdState kb;
	char typed[HB_LINE];

	swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, (int)size - 1);
	swkbdSetHintText(&kb, hint);
	swkbdSetInitialText(&kb, text);
	g_touch_held = 1;
	if (swkbdInputText(&kb, typed, sizeof(typed)) != SWKBD_BUTTON_CONFIRM)
		return 0;
	snprintf(text, size, "%s", typed);
	return 1;
}

static void macro_page_pad(u32 down)
{
	struct hb_macro *m = &g_hb.macro[g_hb_edit];

	if (down & KEY_B) {
		page_enter(MAIN_HOTBAR);
		return;
	}
	if (down & KEY_Y && g_main_at > 0 && g_main_at <= HB_LINES) {
		g_lb_line = g_main_at - 1;
		g_lb_step = 0;
		page_leave();
		page_enter(MAIN_LINE);
		g_main_at = g_main_top = 0;
		return;
	}
	if (!(down & KEY_A))
		return;
	if (g_main_at == 0 && type_text("macro name", m->name, sizeof(m->name)))
		hotbar_save();
	else if (g_main_at > 0 && g_main_at <= HB_LINES &&
		 type_text("/ma \"Dia\" <t>", m->line[g_main_at - 1], HB_LINE))
		hotbar_save();
	else if (g_main_at > HB_LINES)
		macro_start(g_hb_edit);
}

static void bars_pad(u32 down)
{
	struct hb_slot *s = hb_slot(&g_hb, g_hb_bar, g_main_at), t;

	if (down & (KEY_L | KEY_R)) {
		g_hb_bar = (g_hb_bar + (down & KEY_R ? 1 : HB_LAYERS - 1)) %
			   HB_LAYERS;
		s = hb_slot(&g_hb, g_hb_bar, g_main_at);
	}
	if (down & KEY_Y) {
		s->kind = HB_EMPTY;
		g_hb_moving = -1;
		hotbar_save();
	}
	/* A picks a slot up, and A on another, of any bar, swaps the two */
	if (down & KEY_A && g_hb_moving < 0) {
		g_hb_moving = g_main_at;
		g_hb_moving_bar = g_hb_bar;
	} else if (down & KEY_A) {
		t = *hb_slot(&g_hb, g_hb_moving_bar, g_hb_moving);
		*hb_slot(&g_hb, g_hb_moving_bar, g_hb_moving) = *s;
		*s = t;
		g_hb_moving = -1;
		hotbar_save();
	}
}

static void macros_pad(u32 down)
{
	char name[HB_NAME];
	int k;

	if (down & KEY_Y && g_main_at < g_hb.nmacros) {
		if (g_run == g_main_at)
			g_run = -1;
		hb_macro_delete(&g_hb, g_main_at);
		hotbar_save();
	}
	if (!(down & KEY_A))
		return;
	if (g_main_at >= g_hb.nmacros) {
		snprintf(name, sizeof(name), "Macro %d", g_hb.nmacros + 1);
		k = hb_macro_new(&g_hb, name);
		if (k < 0)
			return;
		hotbar_save();
		g_main_at = k;
	}
	g_hb_edit = g_main_at;
	page_leave();
	page_enter(MAIN_MACRO);
	g_main_at = g_main_top = 0;
}

static void presets_pad(u32 down)
{
	struct hb_preset *p = &g_hb.preset[g_main_at];
	char name[HB_NAME];
	int dir = down & KEY_DLEFT ? -1 : down & KEY_DRIGHT ? 1 : 0;

	if (g_main_at >= g_hb.npresets) {
		snprintf(name, sizeof(name), "Hotbar %d", g_hb.npresets + 1);
		if (down & KEY_A && type_text("preset name", name, HB_NAME) &&
		    hb_preset_copy(&g_hb, name) >= 0)
			hotbar_save();
		return;
	}
	if (dir) {
		p->job = (u8)((p->job + ARRAY_SIZE(g_jobs) + dir) %
			      ARRAY_SIZE(g_jobs));
		hotbar_save();
	} else if (down & KEY_Y) {
		hb_preset_delete(&g_hb, g_main_at);
		hotbar_save();
	} else if (down & KEY_A && g_main_at != g_hb.current) {
		g_hb.current = g_main_at;
		hotbar_save();
	} else if (down & KEY_A &&
		   type_text("preset name", p->name, sizeof(p->name))) {
		hotbar_save();
	}
}

enum {
	LBN_NONE,
	LBN_SPELL,
	LBN_JA,
	LBN_WS,
	LBN_PET,
	LBN_ITEM,
	LBN_GEAR,
	LBN_SECONDS,
	LBN_PRESET,
	LBN_RECAST,
	LBN_TEXT
};
enum { LBT_NONE, LBT_ALL, LBT_FOE, LBT_PARTY, LBT_SLOT };

static const struct {
	const char *label, *word;
	u8 names, targets;
} g_lb[] = {
	{ "Cast a spell", "/ma", LBN_SPELL, LBT_ALL },
	{ "Job ability", "/ja", LBN_JA, LBT_ALL },
	{ "Weapon skill", "/ws", LBN_WS, LBT_FOE },
	{ "Pet command", "/pet", LBN_PET, LBT_ALL },
	{ "Use an item", "/item", LBN_ITEM, LBT_ALL },
	{ "Equip gear", "/equip", LBN_GEAR, LBT_SLOT },
	{ "Wait", "/wait", LBN_SECONDS, LBT_NONE },
	{ "Say to the party", "/p", LBN_TEXT, LBT_NONE },
	{ "Say", "/s", LBN_TEXT, LBT_NONE },
	{ "Say to the linkshell", "/l", LBN_TEXT, LBT_NONE },
	{ "A note to yourself", "/echo", LBN_TEXT, LBT_NONE },
	{ "Target", "/target", LBN_NONE, LBT_ALL },
	{ "Attack", "/attack", LBN_NONE, LBT_FOE },
	{ "Check", "/check", LBN_NONE, LBT_FOE },
	{ "Follow", "/follow", LBN_NONE, LBT_ALL },
	{ "Assist", "/assist", LBN_NONE, LBT_PARTY },
	{ "Show a recast", "/recast", LBN_RECAST, LBT_NONE },
	{ "Change preset", "/macro book", LBN_PRESET, LBT_NONE },
	{ "Erase the line", "", LBN_NONE, LBT_NONE },
};

static const struct {
	const char *tag, *label;
} g_lb_target[] = {
	{ "t", "Your target" },
	{ "me", "You" },
	{ "stpc", "Pick a player" },
	{ "stnpc", "Pick a monster or NPC" },
	{ "stpt", "Pick a party member" },
	{ "bt", "The monster you fight" },
	{ "p1", "Party member 2" },
	{ "p2", "Party member 3" },
	{ "p3", "Party member 4" },
	{ "p4", "Party member 5" },
	{ "p5", "Party member 6" },
};

static const char *const g_lb_slot[] = {
	"main", "sub",	"range", "ammo", "head", "body",  "hands", "legs",
	"feet", "neck", "waist", "lear", "rear", "lring", "rring", "back",
};

/* the targets offered for a kind (LBT_...): where they start in the list */
static int lb_targets(int kind, int *from)
{
	*from = kind == LBT_PARTY ? 6 : 0;
	return kind == LBT_SLOT	 ? (int)ARRAY_SIZE(g_lb_slot) :
	       kind == LBT_FOE	 ? 1 :
	       kind == LBT_PARTY ? 5 :
				   (int)ARRAY_SIZE(g_lb_target);
}

/* the target list's row k as a tag (LBT_FOE offers <t>, <bt>, <stnpc>) */
static const char *lb_target_tag(int kind, int k)
{
	static const int foe[] = { 0, 5, 3 };
	int from;

	lb_targets(kind, &from);
	if (kind == LBT_SLOT)
		return g_lb_slot[k];
	if (kind == LBT_FOE)
		return g_lb_target[foe[k]].tag;
	return g_lb_target[from + k].tag;
}

static const char *lb_target_label(int kind, int k)
{
	static const int foe[] = { 0, 5, 3 };
	int from;

	lb_targets(kind, &from);
	if (kind == LBT_SLOT)
		return g_lb_slot[k];
	if (kind == LBT_FOE)
		return g_lb_target[foe[k]].label;
	return g_lb_target[from + k].label;
}

static int lb_target_rows(int kind)
{
	int from;

	return kind == LBT_FOE ? 3 : lb_targets(kind, &from);
}

/* the ids a name list offers: what we know or hold of the kind */
static u16 g_lb_ids[1536];
static int g_lb_n;

static void lb_bits(const u8 *bits, int nbits, u16 add)
{
	for (int i = 1; i < nbits && g_lb_n < (int)ARRAY_SIZE(g_lb_ids); ++i)
		if (bit_of(bits, nbits, i))
			g_lb_ids[g_lb_n++] = (u16)(i + add);
}

static void lb_items(int gear)
{
	u16 races, level;
	u32 jobs;

	for (u32 b = 0; b < (gear ? ARRAY_SIZE(g_gear_bags) : 1); ++b)
		for (int i = 1; i < XI_BAG_SLOTS; ++i) {
			u16 id = g_zone.bag[gear ? g_gear_bags[b] : 0][i].id;
			int seen = 0;

			if (!id ||
			    (gear && !gear_slots(id, &races, &level, &jobs)))
				continue;
			for (int k = 0; k < g_lb_n; ++k)
				seen |= g_lb_ids[k] == id;
			if (!seen && g_lb_n < (int)ARRAY_SIZE(g_lb_ids))
				g_lb_ids[g_lb_n++] = id;
		}
}

/* a job ability in the recast list is marked by LB_JA_MARK */
#define LB_JA_MARK 0x8000

static void lb_list(int names)
{
	g_lb_n = 0;
	switch (names) {
	case LBN_SPELL:
		lb_bits(g_zone.spells, 1024, 0);
		break;
	case LBN_JA:
		lb_bits(g_zone.job_abilities, 512, 0);
		break;
	case LBN_WS:
		lb_bits(g_zone.weapon_skills, 512, 0);
		break;
	case LBN_PET:
		lb_bits(g_zone.pet_abilities, 512, 0);
		break;
	case LBN_RECAST:
		lb_bits(g_zone.spells, 1024, 0);
		lb_bits(g_zone.job_abilities, 512, LB_JA_MARK);
		break;
	case LBN_ITEM:
	case LBN_GEAR:
		lb_items(names == LBN_GEAR);
		break;
	case LBN_SECONDS:
		for (int i = 1; i <= 10; ++i)
			g_lb_ids[g_lb_n++] = (u16)i;
		break;
	case LBN_PRESET:
		for (int i = 1; i <= g_hb.npresets; ++i)
			g_lb_ids[g_lb_n++] = (u16)i;
		break;
	}
}

static const char *lb_name(int names, u16 id)
{
	static char text[40];

	switch (names) {
	case LBN_SPELL:
		return name_in(&g_spell_names, id);
	case LBN_JA:
		return name_in(&g_ability_names, (u16)(512 + id));
	case LBN_WS:
		return name_in(&g_ability_names, id);
	case LBN_PET:
		return name_in(&g_ability_names, (u16)(1024 + id));
	case LBN_RECAST:
		return id & LB_JA_MARK ?
			       name_in(&g_ability_names,
				       (u16)(512 + (id & ~LB_JA_MARK))) :
			       name_in(&g_spell_names, id);
	case LBN_ITEM:
	case LBN_GEAR:
		return item_name(id);
	case LBN_PRESET:
		snprintf(text, sizeof(text), "%u: %s", id,
			 g_hb.preset[id - 1].name);
		return text;
	default:
		snprintf(text, sizeof(text), "%u second%s", id,
			 id == 1 ? "" : "s");
		return text;
	}
}

static int lb_rows(void)
{
	return g_lb_step == 0 ? (int)ARRAY_SIZE(g_lb) :
	       g_lb_step == 1 ? g_lb_n :
				lb_target_rows(g_lb[g_lb_cmd].targets);
}

static void lb_row(int k, struct row *r)
{
	int names = g_lb[g_lb_cmd].names, targets = g_lb[g_lb_cmd].targets;

	if (g_lb_step == 0) {
		snprintf(r->left, sizeof(r->left), "%s", g_lb[k].label);
		snprintf(r->right, sizeof(r->right), "%s", g_lb[k].word);
	} else if (g_lb_step == 1) {
		snprintf(r->left, sizeof(r->left), "%s",
			 lb_name(names, g_lb_ids[k]));
		if (names == LBN_ITEM || names == LBN_GEAR)
			r->icon = g_lb_ids[k];
	} else {
		snprintf(r->left, sizeof(r->left), "%s",
			 lb_target_label(targets, k));
		if (targets != LBT_SLOT)
			snprintf(r->right, sizeof(r->right), "<%s>",
				 lb_target_tag(targets, k));
	}
}

/* the line made, into the macro, and back to it */
static void lb_finish(const char *tag)
{
	struct hb_macro *m = &g_hb.macro[g_hb_edit];
	char *line = m->line[g_lb_line];
	const char *word = g_lb[g_lb_cmd].word;
	int names = g_lb[g_lb_cmd].names;

	if (!word[0])
		line[0] = 0;
	else if (g_lb[g_lb_cmd].targets == LBT_SLOT)
		snprintf(line, HB_LINE, "%s %s \"%s\"", word, tag, g_lb_name);
	else if (names == LBN_SECONDS || names == LBN_PRESET ||
		 names == LBN_TEXT)
		snprintf(line, HB_LINE, "%s %s", word, g_lb_name);
	else if (names && tag)
		snprintf(line, HB_LINE, "%s \"%s\" <%s>", word, g_lb_name, tag);
	else if (names)
		snprintf(line, HB_LINE, "%s \"%s\"", word, g_lb_name);
	else
		snprintf(line, HB_LINE, "%s <%s>", word, tag);
	hotbar_save();
	page_leave();
	page_enter(MAIN_MACRO);
	g_main_at = g_lb_line + 1;
}

static void lb_step(int step)
{
	g_lb_step = step;
	g_main_at = g_main_top = 0;
}

static void lb_pad(u32 down)
{
	int names = g_lb[g_lb_cmd].names, targets;

	if (down & KEY_B) {
		if (g_lb_step == 2 && names)
			lb_step(1);
		else if (g_lb_step)
			lb_step(0);
		else
			page_enter(MAIN_MACRO);
		return;
	}
	if (!(down & KEY_A) || g_main_at >= lb_rows())
		return;
	if (g_lb_step == 0) {
		g_lb_cmd = g_main_at;
		names = g_lb[g_lb_cmd].names;
		g_lb_name[0] = 0;
		if (names == LBN_TEXT) {
			if (type_text(g_lb[g_lb_cmd].label, g_lb_name,
				      sizeof(g_lb_name)))
				lb_finish(NULL);
		} else if (names) {
			lb_list(names);
			lb_step(1);
		} else if (g_lb[g_lb_cmd].targets) {
			lb_step(2);
		} else {
			lb_finish(NULL);
		}
		return;
	}
	targets = g_lb[g_lb_cmd].targets;
	if (g_lb_step == 1) {
		u16 id = g_lb_ids[g_main_at];

		if (names == LBN_SECONDS || names == LBN_PRESET)
			snprintf(g_lb_name, sizeof(g_lb_name), "%u", id);
		else
			snprintf(g_lb_name, sizeof(g_lb_name), "%s",
				 lb_name(names, id));
		if (targets)
			lb_step(2);
		else
			lb_finish(NULL);
		return;
	}
	lb_finish(lb_target_tag(targets, g_main_at));
}

static void hotbar_pad(u32 down)
{
	u32 move = down & (KEY_DUP | KEY_DDOWN);

	/* the Bars' L and R choose the bar, not a page */
	if (g_main == MAIN_MACRO || g_hb_tab != HB_TAB_BARS)
		move |= down & (KEY_L | KEY_R);
	list_move(move, hotbar_rows(), PAGE_ROWS, &g_main_at, &g_main_top);
	if (g_main == MAIN_MACRO) {
		macro_page_pad(down);
		return;
	}
	if (g_main == MAIN_LIB_TYPES) {
		lib_types_pad(down);
		return;
	}
	if (g_main == MAIN_LIB_JOB || g_main == MAIN_LIB_TEXT) {
		lib_pad(down);
		return;
	}
	if (g_main == MAIN_LINE) {
		lb_pad(down);
		return;
	}
	if (down & KEY_B) {
		g_hb_moving = -1;
		page_leave();
		page_enter(MAIN_TOP);
		return;
	}
	if (down & KEY_SELECT) {
		g_hb_tab = (g_hb_tab + 1) % HB_TABS;
		g_hb_moving = -1;
		/* the library opens at our job */
		if (g_hb_tab == HB_TAB_LIBRARY)
			g_lib_job = g_zone.stats.job < LIB_CELLS ?
					    g_zone.stats.job :
					    0;
		g_main_at = g_main_top = 0;
		return;
	}
	if (g_hb_tab == HB_TAB_BARS)
		bars_pad(down);
	else if (g_hb_tab == HB_TAB_MACROS)
		macros_pad(down);
	else if (g_hb_tab == HB_TAB_LIBRARY)
		lib_grid_pad(down);
	else
		presets_pad(down);
	list_move(0, hotbar_rows(), PAGE_ROWS, &g_main_at, &g_main_top);
}

/* a count's step: 1 to 9 by one, then 10 to 90 by ten, and so on */
u32 count_step(u32 count, int up)
{
	u32 step = 1;

	while (step * 10 <= (up ? count : count - 1))
		step *= 10;
	return step;
}

/*
 * One offer to the other player, in its slot of the trade window. Gil
 * (inventory slot 0) is item 0xFFFF. A count of 0 takes the offer back,
 * and the server wants the same item named for that. A change takes back
 * both sides' confirming, as the game's does.
 */
static void trade_put(int o, u32 count)
{
	u8 slot = g_offer_slot[o];

	xi_zone_trade_put(&g_zone, g_offer_at[o],
			  slot ? g_zone.bag[0][slot].id : 0xFFFF, slot, count);
	g_we_ok = g_they_ok = 0;
}

/* gil has the trade window's first slot, items the eight after it */
static u8 free_window_slot(int slot)
{
	u8 w = 1;

	if (!slot)
		return 0;
	for (int k = 0; k < g_noffer; ++k) {
		if (g_offer_at[k] == w) {
			++w;
			k = -1;
		}
	}
	return w;
}

static void trade_close(void)
{
	g_ptrade = 0;
	g_noffer = 0;
	g_menu = 0;
	g_menu_list = 0;
	show_menu();
}

/*
 * The trade's list: A puts the slot's item in the offer or takes it out,
 * left and right change how many, Y hands the offer to the target (an
 * NPC) or confirms it (a player's trade), B lets it go
 */
static int trade_pad(u32 down)
{
	int slot = g_menu_n ? g_menu_ids[g_menu_at] : -1;
	int o = slot >= 0 ? offered(slot) : -1;
	u32 have = slot >= 0 ? g_zone.bag[0][slot].count : 0;

	if (down & KEY_A && slot >= 0) {
		if (o >= 0) {
			if (g_ptrade)
				trade_put(o, 0);
			--g_noffer;
			memmove(g_offer_slot + o, g_offer_slot + o + 1,
				g_noffer - o);
			memmove(g_offer_at + o, g_offer_at + o + 1,
				g_noffer - o);
			memmove(g_offer_count + o, g_offer_count + o + 1,
				(g_noffer - o) * sizeof(*g_offer_count));
		} else if (g_noffer < XI_TRADE_SLOTS) {
			g_offer_at[g_noffer] = free_window_slot(slot);
			g_offer_slot[g_noffer] = (u8)slot;
			g_offer_count[g_noffer] = slot == 0 ? 1 : have;
			if (g_ptrade)
				trade_put(g_noffer, g_offer_count[g_noffer]);
			++g_noffer;
		}
		return 1;
	}
	if (down & (KEY_DLEFT | KEY_DRIGHT) && o >= 0) {
		u32 c = g_offer_count[o];

		if (down & KEY_DRIGHT)
			c += count_step(c, 1);
		else if (c > 1)
			c -= count_step(c, 0);
		/* taken back first, or the server counts it twice */
		if (g_ptrade)
			trade_put(o, 0);
		g_offer_count[o] = c > have ? have : c;
		if (g_ptrade)
			trade_put(o, g_offer_count[o]);
		return 1;
	}
	if (g_ptrade && down & KEY_Y) {
		xi_zone_trade_answer(&g_zone, XI_TRADE_CONFIRM);
		g_we_ok = 1;
		say_long("You confirm the trade.");
		return 1;
	}
	if (g_ptrade && down & KEY_B) {
		xi_zone_trade_answer(&g_zone, XI_TRADE_CANCEL);
		say_long("Trade cancelled.");
		trade_close();
		return 1;
	}
	if (down & KEY_Y) {
		if (g_noffer && g_target >= 0) {
			xi_zone_trade(&g_zone, g_zone.entity[g_target].id,
				      (u16)g_target, g_offer_slot,
				      g_offer_count, g_noffer);
			log_line("trade %d to %u: %s\n", g_noffer, g_target,
				 name_of(g_zone.entity[g_target].id));
		}
		g_noffer = 0;
		g_menu = 0;
		return 1;
	}
	if (down & KEY_B)
		g_noffer = 0;
	return 0;
}

/*
 * A shop's page, which the server opens (0x03E) after its list (0x03C):
 * what it sells and its prices, or what we hold. Y goes from one to the
 * other, left and right choose how many, A buys, or asks the price and
 * then, A again, sells.
 */
static int g_shop_at, g_shop_top;
static u32 g_shop_count = 1;
static u32 g_shop_opens, g_shop_bought, g_shop_bag;
static u32 g_appraisals;
static int g_asked; /* a price asked for, not yet come */
static int g_priced; /* a price come: A sells, B does not */
static u8 g_sell_slots[XI_BAG_SLOTS];
static int g_nsell;

static void sell_list(void)
{
	g_nsell = 0;
	for (int i = 1; i < XI_BAG_SLOTS; ++i)
		if (g_zone.bag[0][i].id && g_zone.bag[0][i].count)
			g_sell_slots[g_nsell++] = (u8)i;
}

static int shop_rows(void)
{
	if (g_guild)
		return g_shop == SHOP_BUY ? g_zone.nguild_buy :
					    g_zone.nguild_sell;
	return g_shop == SHOP_BUY ? g_zone.nshop : g_nsell;
}

/* the inventory slot holding item, and how many it holds; 0 for none */
static int held_slot(u16 item, u32 *count)
{
	for (int i = 1; i < XI_BAG_SLOTS; ++i)
		if (g_zone.bag[0][i].id == item && g_zone.bag[0][i].count) {
			*count = g_zone.bag[0][i].count;
			return i;
		}
	*count = 0;
	return 0;
}

/*
 * A guild's row: what it sells with its stock and price, or what it
 * buys with how many more it takes and its price, grey when we hold
 * none of it
 */
static void guild_row(int k, struct row *r)
{
	const struct xi_guild_item *it = g_shop == SHOP_BUY ?
						 &g_zone.guild_buy[k] :
						 &g_zone.guild_sell[k];
	u32 have;

	snprintf(r->left, sizeof(r->left), "%s", item_name(it->item));
	r->icon = it->item;
	if (g_shop == SHOP_BUY) {
		snprintf(r->right, sizeof(r->right), "x%u  %ld gil", it->count,
			 (long)it->price);
		if (!it->count)
			r->colour = UI_GREY;
		return;
	}
	snprintf(r->right, sizeof(r->right), "%u/%u  %ld gil", it->count,
		 it->most, (long)it->price);
	if (!held_slot(it->item, &have) || it->count >= it->most)
		r->colour = UI_GREY;
}

static void shop_row(int k, struct row *r)
{
	if (g_guild) {
		guild_row(k, r);
		return;
	}
	if (g_shop == SHOP_BUY) {
		const struct xi_shop_item *it = &g_zone.shop[k];

		snprintf(r->left, sizeof(r->left), "%s", item_name(it->item));
		r->icon = it->item;
		snprintf(r->right, sizeof(r->right), "%lu gil",
			 (unsigned long)it->price);
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s",
		 item_name(g_zone.bag[0][g_sell_slots[k]].id));
	r->icon = g_zone.bag[0][g_sell_slots[k]].id;
	if (g_zone.bag[0][g_sell_slots[k]].count > 1)
		snprintf(r->right, sizeof(r->right), "%lu",
			 (unsigned long)g_zone.bag[0][g_sell_slots[k]].count);
}

static void show_shop(void)
{
	char gil[24], keys[64];

	if (!g_ui || !g_shop) {
		page_closed();
		return;
	}
	if (g_shop == SHOP_MENUS) {
		menus_draw();
		return;
	}
	snprintf(gil, sizeof(gil), "%lu gil",
		 (unsigned long)g_zone.bag[0][0].count);
	if (g_priced)
		snprintf(keys, sizeof(keys), "Sell for %lu gil?  A: yes  B: no",
			 (unsigned long)g_zone.appraise_price);
	else if (g_asked)
		snprintf(keys, sizeof(keys), "Asking the price...");
	else
		snprintf(keys, sizeof(keys),
			 "%s %lu  Left/Right: how many  Y: %s",
			 g_shop == SHOP_BUY ? "A: buy" : "A: sell",
			 (unsigned long)g_shop_count,
			 g_shop == SHOP_BUY ? "sell" : "buy");
	page_list(g_guild ?
			  (g_shop == SHOP_BUY ? "Guild: Buy" : "Guild: Sell") :
		  g_shop == SHOP_BUY ? "Buy" :
				       "Sell",
		  gil, shop_rows(), g_shop_at, g_shop_top, shop_row,
		  g_shop == SHOP_BUY ? "Nothing for sale." : "Nothing to sell.",
		  keys);
}

static void shop_set(int page)
{
	g_shop = page;
	g_shop_at = g_shop_top = 0;
	g_shop_count = 1;
	g_asked = g_priced = 0;
	sell_list();
	show_shop();
}

/*
 * A guild shop: opened or closed (0x086), its lists come, and what we
 * bought or sold, said as the game says it
 */
static void guilds(void)
{
	static u32 opens, lists, trades;
	char line[96];

	if (g_zone.guild_opens != opens) {
		opens = g_zone.guild_opens;
		if (g_zone.guild_state) {
			say_long(g_zone.guild_state == 2 ?
					 "The guild is closed today." :
					 "The guild is closed now.");
		} else if (g_ui) {
			keep_greeting();
			g_menu = 0;
			g_guild = 1;
			g_zone.nguild_buy = g_zone.nguild_sell = 0;
			xi_zone_guild_list(&g_zone, 0);
			shop_set(SHOP_BUY);
		}
	}
	if (g_zone.guild_lists != lists) {
		lists = g_zone.guild_lists;
		if (g_guild && g_shop)
			show_shop();
	}
	if (g_zone.guild_trades == trades)
		return;
	trades = g_zone.guild_trades;
	if (g_zone.guild_traded > 0)
		snprintf(line, sizeof(line), "You %s %d %s.",
			 g_zone.guild_sold ? "sold" : "bought",
			 g_zone.guild_traded, item_name(g_zone.guild_item));
	else
		snprintf(line, sizeof(line), "You could not %s it.",
			 g_zone.guild_sold ? "sell" : "buy");
	chat_line(0, line);
	if (g_guild && g_shop)
		show_shop();
}

/* A on a guild's row: buys, or sells from the first stack we hold */
static void guild_trade(void)
{
	const struct xi_guild_item *it = g_shop == SHOP_BUY ?
						 &g_zone.guild_buy[g_shop_at] :
						 &g_zone.guild_sell[g_shop_at];
	u32 have;
	int slot = held_slot(it->item, &have);

	if (g_shop == SHOP_BUY) {
		xi_zone_guild_trade(&g_zone, it->item, 0, (int)g_shop_count, 0);
	} else if (slot) {
		xi_zone_guild_trade(
			&g_zone, it->item, slot,
			(int)(g_shop_count < have ? g_shop_count : have), 1);
	}
	log_line("guild: %s %lu of %u\n", g_shop == SHOP_BUY ? "buy" : "sell",
		 (unsigned long)g_shop_count, it->item);
}

/* the server's shop: opened, a price, a purchase, the inventory changed */
static void shops(void)
{
	if (menus_poll(&g_zone, &g_login) && g_ui) {
		keep_greeting();
		g_menu = 0;
		g_shop = SHOP_MENUS;
		show_shop();
	}
	if (g_shop == SHOP_MENUS)
		return;
	guilds();
	if (g_zone.shop_opens != g_shop_opens) {
		g_shop_opens = g_zone.shop_opens;
		g_guild = 0;
		log_line("shop: %u items\n", g_zone.nshop);
		keep_greeting();
		g_menu = 0;
		shop_set(SHOP_BUY);
	}
	if (!g_shop)
		return;
	if (g_zone.appraisals != g_appraisals) {
		g_appraisals = g_zone.appraisals;
		if (g_asked) {
			g_asked = 0;
			g_priced = 1;
			show_shop();
		}
	}
	if (g_zone.bought != g_shop_bought) {
		u16 at = g_zone.bought_index;
		char line[96];

		g_shop_bought = g_zone.bought;
		for (int k = 0; k < g_zone.nshop; ++k)
			if (g_zone.shop[k].index == at) {
				snprintf(line, sizeof(line),
					 "You bought %lu %s.",
					 (unsigned long)g_zone.bought_count,
					 item_name(g_zone.shop[k].item));
				chat_line(0, line);
			}
	}
	if (g_zone.bag_changes != g_shop_bag) {
		g_shop_bag = g_zone.bag_changes;
		if (g_shop == SHOP_SELL && !g_priced) {
			sell_list();
			if (g_shop_at >= g_nsell)
				g_shop_at = g_nsell ? g_nsell - 1 : 0;
		}
		show_shop();
	}
}

static void shop_pad(u32 down)
{
	int n = shop_rows();
	u32 most;

	if (g_shop == SHOP_MENUS && !menus_pad(down)) {
		forget_said();
		g_shop = 0;
		page_closed();
	}
	if (!down || g_shop == SHOP_MENUS)
		return;
	if (g_priced || g_asked) {
		if (g_priced && down & KEY_A) {
			xi_zone_shop_sell(&g_zone);
			log_line("shop: sold slot %u for %lu\n",
				 g_zone.appraise_slot,
				 (unsigned long)g_zone.appraise_price);
		}
		if (down & (KEY_A | KEY_B))
			g_asked = g_priced = 0;
		show_shop();
		return;
	}
	if (down & (KEY_DUP | KEY_DDOWN | KEY_L | KEY_R)) {
		list_move(down, n, PAGE_ROWS, &g_shop_at, &g_shop_top);
		g_shop_count = 1;
	}
	most = g_shop == SHOP_BUY || g_guild ? 99 :
	       n ? g_zone.bag[0][g_sell_slots[g_shop_at]].count :
		   1;
	if (down & KEY_DRIGHT)
		g_shop_count += count_step(g_shop_count, 1);
	else if (down & KEY_DLEFT && g_shop_count > 1)
		g_shop_count -= count_step(g_shop_count, 0);
	if (g_shop_count > most)
		g_shop_count = most;
	if (down & KEY_A && n && g_guild) {
		guild_trade();
	} else if (down & KEY_A && n && g_shop == SHOP_BUY) {
		xi_zone_shop_buy(&g_zone, g_zone.shop[g_shop_at].index,
				 g_shop_count);
		log_line("shop: buy %lu of %u\n", (unsigned long)g_shop_count,
			 g_zone.shop[g_shop_at].item);
	} else if (down & KEY_A && n) {
		u8 slot = g_sell_slots[g_shop_at];

		xi_zone_shop_appraise(&g_zone, slot, g_zone.bag[0][slot].id,
				      g_shop_count);
		g_asked = 1;
	}
	if (down & KEY_Y) {
		if (g_guild)
			xi_zone_guild_list(&g_zone, g_shop == SHOP_BUY);
		shop_set(g_shop == SHOP_BUY ? SHOP_SELL : SHOP_BUY);
		return;
	}
	if (down & KEY_B) {
		forget_said();
		g_shop = 0;
		page_closed();
		return;
	}
	show_shop();
}

/*
 * Our bags: Y goes from bag to bag (those we have). In another bag, A
 * moves the stack under the cursor to the inventory. In the inventory,
 * A asks where it goes ("Move to", g_bag_to): the bags that take it
 * here, each with its free slots, the one used last first; A moves it,
 * B keeps it. The Mog Safes, the Storage and the Mog Locker take items
 * only in our Mog House, so out of it they are not offered. The
 * Wardrobes take only gear, which the server checks.
 */
static const char *const g_bag_name[] = {
	"Inventory",	  "Mog Safe",	 "Storage",	   "",
	"Mog Locker",	  "Mog Satchel", "Mog Sack",	   "Mog Case",
	"Mog Wardrobe",	  "Mog Safe 2",	 "Mog Wardrobe 2", "Mog Wardrobe 3",
	"Mog Wardrobe 4",
};
#define BAGS_SHOWN XI_BAGS
static int g_bag, g_bag_at, g_bag_top;
static u8 g_bag_slots[XI_BAG_SLOTS];
static int g_nbag;
static u32 g_bag_seen;
static int g_bag_to, g_to_at, g_to_top, g_nto, g_to_last = 1;
static u8 g_to[BAGS_SHOWN];

/* whether the inventory's stacks may go into bag b here */
static int bag_takes_here(int b)
{
	static const u8 at_home[] = { 1, 2, 4, 9 };

	if (b <= 0 || b >= BAGS_SHOWN || !g_bag_name[b][0] ||
	    !g_zone.bag_size[b])
		return 0;
	for (size_t k = 0; k < sizeof(at_home); ++k)
		if (b == at_home[k])
			return g_zone.in_mog_house;
	return 1;
}

/* bag b's empty slots (its size counts one more than its slots) */
static int bag_free(int b)
{
	int n = g_zone.bag_size[b] ? g_zone.bag_size[b] - 1 : 0;

	for (int i = 1; i < XI_BAG_SLOTS; ++i)
		if (g_zone.bag[b][i].id && g_zone.bag[b][i].count)
			--n;
	return n < 0 ? 0 : n;
}

static void bag_list(void)
{
	g_nbag = 0;
	for (int i = 1; i < XI_BAG_SLOTS; ++i)
		if (g_zone.bag[g_bag][i].id && g_zone.bag[g_bag][i].count)
			g_bag_slots[g_nbag++] = (u8)i;
	if (g_bag_at >= g_nbag)
		g_bag_at = g_nbag ? g_nbag - 1 : 0;
}

static void bag_row(int k, struct row *r)
{
	const struct xi_item *it = &g_zone.bag[g_bag][g_bag_slots[k]];

	snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
	r->icon = it->id;
	if (it->count > 1)
		snprintf(r->right, sizeof(r->right), "%lu",
			 (unsigned long)it->count);
}

/* "Move to": the bags that take the inventory's stacks here */
static void to_open(void)
{
	g_nto = 0;
	g_to_at = g_to_top = 0;
	for (int b = 1; b < BAGS_SHOWN; ++b)
		if (bag_takes_here(b)) {
			if (b == g_to_last)
				g_to_at = g_nto;
			g_to[g_nto++] = (u8)b;
		}
	if (g_to_at >= PAGE_ROWS)
		g_to_top = g_to_at - PAGE_ROWS + 1;
	g_bag_to = 1;
}

static void to_row(int k, struct row *r)
{
	int empty = bag_free(g_to[k]);

	snprintf(r->left, sizeof(r->left), "%s", g_bag_name[g_to[k]]);
	snprintf(r->right, sizeof(r->right), "%d free", empty);
	if (!empty)
		r->colour = UI_GREY;
}

static void show_bags(void)
{
	char corner[16];

	if (!g_ui || !g_bags) {
		page_closed();
		return;
	}
	if (g_bag_to) {
		page_list("Move to", "", g_nto, g_to_at, g_to_top, to_row,
			  "No bag takes items here.", "A: move  B: back");
		return;
	}
	snprintf(corner, sizeof(corner), "%d/%u", g_nbag,
		 g_zone.bag_size[g_bag] ? g_zone.bag_size[g_bag] - 1u : 0u);
	page_list(g_bag_name[g_bag], corner, g_nbag, g_bag_at, g_bag_top,
		  bag_row, "Empty.",
		  g_bag ? "A: to Inventory  Y: next bag  SELECT: sort" :
			  "A: move to...  Y: next bag  SELECT: sort");
}

/* the next bag we have after g_bag, round to the inventory */
static int next_bag(int from)
{
	for (int k = 1; k <= BAGS_SHOWN; ++k) {
		int b = (from + k) % BAGS_SHOWN;

		if (b == 0 || (g_bag_name[b][0] && g_zone.bag_size[b]))
			return b;
	}
	return 0;
}

static void bags_open(void)
{
	g_bags = 1;
	g_bag = 0;
	g_bag_to = 0;
	g_bag_at = g_bag_top = 0;
	g_bag_seen = g_zone.bag_changes;
	bag_list();
	show_bags();
}

static void bag_move(int to)
{
	u8 slot = g_bag_slots[g_bag_at];

	xi_zone_move(&g_zone, g_zone.bag[g_bag][slot].count, (u8)g_bag, slot,
		     (u8)to, XI_ANY_SLOT);
	log_line("move bag %d slot %u to bag %d\n", g_bag, slot, to);
}

static void bags_pad(u32 down)
{
	if (g_zone.bag_changes != g_bag_seen) {
		g_bag_seen = g_zone.bag_changes;
		bag_list();
		show_bags();
	}
	if (!down)
		return;
	if (g_bag_to) {
		list_move(down, g_nto, PAGE_ROWS, &g_to_at, &g_to_top);
		if (down & KEY_A && g_nto && g_bag_at < g_nbag) {
			g_to_last = g_to[g_to_at];
			bag_move(g_to_last);
		}
		if (down & (KEY_A | KEY_B))
			g_bag_to = 0;
		show_bags();
		return;
	}
	list_move(down, g_nbag, PAGE_ROWS, &g_bag_at, &g_bag_top);
	if (down & KEY_A && g_nbag) {
		if (g_bag)
			bag_move(0);
		else
			to_open();
	}
	if (down & KEY_SELECT)
		xi_zone_sort(&g_zone, g_bag);
	if (down & KEY_Y) {
		g_bag = next_bag(g_bag);
		g_bag_at = g_bag_top = 0;
		bag_list();
	}
	if (down & KEY_B) {
		g_bags = 0;
		page_closed();
		return;
	}
	show_bags();
}

/*
 * The Mog House's pages, as the game's: the Moogle's menu (0x02E) and
 * the room's door. Storage opens the bags page on a bag; Change Jobs
 * asks the server (0x100). The rest are the game's names, not yet ours.
 */
enum {
	MOG_TOP = 1,
	MOG_STORAGE,
	MOG_JOBS,
	MOG_JOB_LIST,
	DOOR_ASK,
	DOOR_AREA,
	DOOR_TOWN,
	CHECK_GEAR, /* a player checked (0x0C9): their jobs and gear */
	BAZAAR_LIST, /* a player's bazaar (0x105): A buys one */
	DBOX_LIST, /* the delivery box (0x04B): A takes or sends an item */
	DBOX_PICK, /* what to send from the inventory */
	LAYOUT_LIST, /* the furniture in our safes: A places one */
	LAYOUT_PLACE, /* where it goes */
	GARDEN_POTS, /* the installed gardening pots */
	GARDEN_DO, /* what to do with one */
	GARDEN_ITEM, /* the seed or crystal to give it */
};
static void check_row(int k, struct row *r);
static u32 g_bazaar_of; /* whose bazaar the page shows */
/* the send box's slot an item goes in, and the inventory's slots */
static int g_dbox_slot;
static u8 g_dbox_inv[XI_BAG_SLOTS];

/*
 * An inventory slot's item sent from the send box's chosen slot: how
 * many from the number pad when there are more than one, and to whom
 * from the keyboard
 */
static void dbox_send(int slot)
{
	SwkbdState kb;
	char text[16] = "", to[16] = "";
	u32 count = g_zone.bag[0][slot].count;

	if (count > 1) {
		swkbdInit(&kb, SWKBD_TYPE_NUMPAD, 2, 9);
		swkbdSetHintText(&kb, "how many");
		g_touch_held = 1;
		if (swkbdInputText(&kb, text, sizeof(text)) !=
			    SWKBD_BUTTON_CONFIRM ||
		    !text[0])
			return;
		if (strtoul(text, NULL, 10) < count)
			count = (u32)strtoul(text, NULL, 10);
	}
	swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, 15);
	swkbdSetHintText(&kb, "send to");
	g_touch_held = 1;
	if (swkbdInputText(&kb, to, sizeof(to)) != SWKBD_BUTTON_CONFIRM ||
	    !to[0] || !count)
		return;
	xi_zone_dbox_send(&g_zone, g_dbox_slot, slot, count, to);
	log_line("delivery box: %lu of slot %d to %s\n", (unsigned long)count,
		 slot, to);
}
enum {
	MOG_ROW_STORAGE,
	MOG_ROW_DBOX,
	MOG_ROW_JOBS,
	MOG_ROW_GARDEN,
	MOG_ROW_LAYOUT,
	MOG_ROW_OPEN,
	MOG_ROWS = 7
};
static const char *const g_mog_rows[MOG_ROWS] = {
	"Storage", "Delivery Box", "Change Jobs", "Gardening",
	"Layout",  "Open Mog",	   "Remodel",
};
static const char *const g_job_long[] = {
	"",	    "Warrior",	 "Monk",	"White Mage",	"Black Mage",
	"Red Mage", "Thief",	 "Paladin",	"Dark Knight",	"Beastmaster",
	"Bard",	    "Ranger",	 "Samurai",	"Ninja",	"Dragoon",
	"Summoner", "Blue Mage", "Corsair",	"Puppetmaster", "Dancer",
	"Scholar",  "Geomancer", "Rune Fencer",
};
#define JOBS_LONG ((int)ARRAY_SIZE(g_job_long) - 1)

static const char *job_long(u8 job)
{
	return job && job <= JOBS_LONG ? g_job_long[job] : "None";
}
/*
 * a town's other areas, by MyRoomExitBit (LandSandBoat's
 * moghouseCityExit): the door's mode is the row plus 1
 */
static const struct {
	u8 bit;
	const char *areas[4];
} g_mog_towns[] = {
	{ 1,
	  { "Southern San d'Oria.", "Northern San d'Oria.",
	    "Port San d'Oria." } },
	{ 2, { "Bastok Mines.", "Bastok Markets.", "Port Bastok." } },
	{ 3,
	  { "Windurst Waters.", "Windurst Walls.", "Port Windurst.",
	    "Windurst Woods." } },
	{ 4,
	  { "Ru'Lude Gardens.", "Upper Jeuno.", "Lower Jeuno.",
	    "Port Jeuno." } },
	{ 5, { "Al Zahbi.", "Aht Urhgan Whitegate." } },
	{ 9, { "Western Adoulin.", "Eastern Adoulin." } },
};
#define MOG_GARDEN_MODE 127
#define DOWNSTAIRS_MODE 126
#define UPSTAIRS_MODE 125
/* the game's tint for the Mog Garden, which the server may turn away */
#define MOG_GARDEN_COLOUR 0xE8A0B0FFu
static int g_mog_at, g_mog_top, g_mog_main;
static u8 g_mog_bags[XI_BAGS];

static const char *const *mog_town(int *n)
{
	for (size_t k = 0; k < ARRAY_SIZE(g_mog_towns); ++k) {
		if (g_mog_towns[k].bit != g_zone.mog_exit)
			continue;
		*n = 0;
		while (*n < 4 && g_mog_towns[k].areas[*n])
			++*n;
		return g_mog_towns[k].areas;
	}
	*n = 0;
	return NULL;
}

/*
 * The furniture in our two safes, each as its bag and slot (bag << 8 |
 * slot): every piece, or the installed gardening pots
 */
static u16 g_furn_list[2 * XI_BAG_SLOTS];
static int g_pot;

static int furn_list(int pots)
{
	static const u8 safes[] = { MOG_SAFE, MOG_SAFE2 };
	int n = 0;

	if (!furn_open())
		return 0;
	for (size_t s = 0; s < ARRAY_SIZE(safes); ++s) {
		for (int k = 1; k < XI_BAG_SLOTS; ++k) {
			const struct xi_item *it = &g_zone.bag[safes[s]][k];
			const struct furn_entry *e;

			if (!it->id)
				continue;
			e = furn_entry(it->id);
			if (!e || (pots && (!(e->flags & FURN_POT) ||
					    !(it->ext[1] & FURN_INSTALLED))))
				continue;
			g_furn_list[n++] = (u16)(safes[s] << 8 | k);
		}
	}
	return n;
}

static const struct xi_item *furn_item(int k)
{
	u16 at = g_furn_list[k];

	return &g_zone.bag[at >> 8][at & 0xff];
}

/* the cells a piece covers turned as its extra data says */
static void furn_size(const struct furn_entry *e, const u8 *ext, int *w, int *d)
{
	*w = ext[9] & 1 ? e->depth : e->width;
	*d = ext[9] & 1 ? e->width : e->depth;
}

/*
 * The next installed piece on our floor, but the one being placed, from
 * *at (0 for the first): 0 when there are no more
 */
static int furn_next(int *at, const struct xi_item **it,
		     const struct furn_entry **e)
{
	while (*at < 2 * XI_BAG_SLOTS) {
		int k = *at % XI_BAG_SLOTS;
		u8 bag = *at < XI_BAG_SLOTS ? MOG_SAFE : MOG_SAFE2;

		++*at;
		if (!k || (bag == g_lay.bag && k == g_lay.slot))
			continue;
		*it = &g_zone.bag[bag][k];
		if (!(*it)->id || !((*it)->ext[1] & FURN_INSTALLED) ||
		    ((*it)->ext[1] & FURN_UPSTAIRS) != !!g_zone.mog_upstairs)
			continue;
		*e = furn_entry((*it)->id);
		if (*e)
			return 1;
	}
	return 0;
}

/*
 * How high a piece for a table stands at its cell: on a surface piece
 * there, at its height (in tenths, as the server checks), else on the
 * floor
 */
static int furn_level(const struct furn_entry *e, const u8 *ext)
{
	const struct xi_item *it;
	const struct furn_entry *o;

	if (!(e->flags & FURN_ON_TABLE))
		return 0;
	for (int at = 0; furn_next(&at, &it, &o);) {
		int w, d;

		if (!(o->flags & FURN_SURFACE))
			continue;
		furn_size(o, it->ext, &w, &d);
		if (ext[6] >= it->ext[6] && ext[6] < it->ext[6] + w &&
		    ext[8] >= it->ext[8] && ext[8] < it->ext[8] + d)
			return o->height / 10;
	}
	return 0;
}

/*
 * Why the server would not take the piece where g_lay puts it, or NULL
 * when it would (LandSandBoat's 0x0FA checks): its cells on the floor's
 * grid, downstairs not the 8 by 18 cells in front of the door, no other
 * floor piece on them when it stands on the floor, and a wall place no
 * other piece hangs on. Gardening pots stay downstairs. The server
 * refuses without a word, so the viewer says why.
 */
static const char *furn_why(const struct furn_entry *e)
{
	const u8 *ext = g_lay.ext;
	int up = !!g_zone.mog_upstairs, w, d;
	const struct xi_item *it;
	const struct furn_entry *o;

	if (up && e->flags & FURN_POT)
		return "Gardening pots stay downstairs.";
	if (e->flags & FURN_WALL) {
		for (int at = 0; furn_next(&at, &it, &o);)
			if (o->flags & FURN_WALL && it->ext[6] == ext[6])
				return "Something hangs there already.";
		return NULL;
	}
	furn_size(e, ext, &w, &d);
	for (int x = ext[6]; x < ext[6] + w; ++x)
		for (int z = ext[8]; z < ext[8] + d; ++z)
			if (x >= 2 * g_furn.middle[up][0] ||
			    z >= 2 * g_furn.middle[up][1] ||
			    (!up && x >= 6 && x <= 13 && z <= 17))
				return "It cannot stand there.";
	if (ext[7])
		return NULL;
	for (int at = 0; furn_next(&at, &it, &o);) {
		int ow, od;

		if (o->flags & FURN_WALL || it->ext[7])
			continue;
		furn_size(o, it->ext, &ow, &od);
		if (ext[6] < it->ext[6] + ow && it->ext[6] < ext[6] + w &&
		    ext[8] < it->ext[8] + od && it->ext[8] < ext[8] + d)
			return "Another piece stands there.";
	}
	return NULL;
}

/* a piece not yet on this floor starts on the first cells it fits */
static void lay_free_spot(const struct furn_entry *e)
{
	int up = !!g_zone.mog_upstairs;

	if (e->flags & FURN_WALL)
		return;
	for (int z = 0; z < 2 * g_furn.middle[up][1]; ++z)
		for (int x = 0; x < 2 * g_furn.middle[up][0]; ++x) {
			g_lay.ext[6] = (u8)x;
			g_lay.ext[8] = (u8)z;
			g_lay.ext[7] = (u8)furn_level(e, g_lay.ext);
			if (!furn_why(e))
				return;
		}
	g_lay.ext[6] = g_lay.ext[7] = g_lay.ext[8] = 0;
}

/* the wall places of the floor we are on */
static int furn_walls(const struct furn_wall **walls)
{
	int floor = g_zone.mog_upstairs		      ? FURN_UP :
		    g_zone.mog_room == FURN_OWN_WALLS ? FURN_DOWN_OWN :
							FURN_DOWN;

	*walls = g_furn.wall[floor];
	return (int)g_furn.nwalls[floor];
}

/* the Layout page starts placing the piece in the list's row k */
static void lay_start(int k)
{
	const struct xi_item *it = furn_item(k);
	const struct furn_entry *e = furn_entry(it->id);
	const struct furn_wall *walls;
	int fresh = !(it->ext[1] & FURN_INSTALLED) ||
		    (it->ext[1] & FURN_UPSTAIRS) != !!g_zone.mog_upstairs;

	g_lay.on = 1;
	g_lay.bag = (u8)(g_furn_list[k] >> 8);
	g_lay.slot = (u8)(g_furn_list[k] & 0xff);
	memcpy(g_lay.ext, it->ext, XI_ITEM_EXT);
	if (fresh) {
		g_lay.ext[6] = g_lay.ext[7] = g_lay.ext[8] = 0;
		g_lay.ext[9] = 0;
	}
	g_lay.ext[1] = (u8)((g_lay.ext[1] & ~FURN_UPSTAIRS) | FURN_INSTALLED |
			    (g_zone.mog_upstairs ? FURN_UPSTAIRS : 0));
	if (e && fresh)
		lay_free_spot(e);
	if (e && e->flags & FURN_WALL && furn_walls(&walls) > g_lay.ext[6])
		g_lay.ext[9] = (u8)walls[g_lay.ext[6]].turn;
	if (e)
		g_lay.ext[7] = (u8)furn_level(e, g_lay.ext);
}

/*
 * The D-pad moves the piece a cell the way the screen shows (up is the
 * camera's forward, the axis nearest it), or to the next wall place;
 * L and R turn it a quarter
 */
static void lay_pad(u32 down)
{
	const struct xi_item *it = &g_zone.bag[g_lay.bag][g_lay.slot];
	const struct furn_entry *e = furn_entry(it->id);
	const struct furn_wall *walls;
	float fx = sinf(g_yaw), fz = cosf(g_yaw), mx = 0, mz = 0;
	int up = !!g_zone.mog_upstairs;

	if (!e)
		return;
	if (e->flags & FURN_WALL) {
		int n = furn_walls(&walls);

		if (n && down & (KEY_RIGHT | KEY_UP))
			g_lay.ext[6] = (u8)((g_lay.ext[6] + 1) % n);
		if (n && down & (KEY_LEFT | KEY_DOWN))
			g_lay.ext[6] = (u8)((g_lay.ext[6] + n - 1) % n);
		if (n)
			g_lay.ext[9] = (u8)walls[g_lay.ext[6] % n].turn;
		return;
	}
	if (down & KEY_UP) {
		mx += fx;
		mz += fz;
	}
	if (down & KEY_DOWN) {
		mx -= fx;
		mz -= fz;
	}
	if (down & KEY_RIGHT) {
		mx += fz;
		mz -= fx;
	}
	if (down & KEY_LEFT) {
		mx -= fz;
		mz += fx;
	}
	if (fabsf(mx) > fabsf(mz) && fabsf(mx) > 0.1f) {
		int x = g_lay.ext[6] + (mx > 0 ? 1 : -1);

		if (x >= 0 && x < 2 * g_furn.middle[up][0])
			g_lay.ext[6] = (u8)x;
	} else if (fabsf(mz) > 0.1f) {
		int z = g_lay.ext[8] + (mz > 0 ? 1 : -1);

		if (z >= 0 && z < 2 * g_furn.middle[up][1])
			g_lay.ext[8] = (u8)z;
	}
	if (down & KEY_R)
		g_lay.ext[9] = (u8)((g_lay.ext[9] + 1) & 3);
	if (down & KEY_L)
		g_lay.ext[9] = (u8)((g_lay.ext[9] + 3) & 3);
	g_lay.ext[7] = (u8)furn_level(e, g_lay.ext);
}

/* the piece placed where g_lay has it, when the server would take it */
static int lay_place(void)
{
	const struct xi_item *it = &g_zone.bag[g_lay.bag][g_lay.slot];
	const struct furn_entry *e = furn_entry(it->id);
	u8 at[4] = { g_lay.ext[6], g_lay.ext[7], g_lay.ext[8], g_lay.ext[9] };
	const char *why = e ? furn_why(e) : "No layout for this piece.";

	if (why) {
		say_long(why);
		log_line("layout: item %u refused at %u, %u: %s\n", it->id,
			 at[0], at[2], why);
		return 0;
	}
	if (e->flags & FURN_WALL)
		at[1] = at[2] = 0;
	xi_zone_furn_place(&g_zone, it->id, g_lay.bag, g_lay.slot,
			   (u8) !!g_zone.mog_upstairs, at);
	log_line("layout: item %u to %u, %u, %u turn %u\n", it->id, at[0],
		 at[1], at[2], at[3]);
	g_lay.changed = 1;
	return 1;
}

/* the layout done (0x0FA of no item), once anything moved */
static void lay_done(void)
{
	static const u8 none[4];

	g_lay.on = 0;
	if (g_lay.changed)
		xi_zone_furn_place(&g_zone, 0, 0, 0, 0, none);
	g_lay.changed = 0;
}

/*
 * A pot's stage (its extra data's first byte, LandSandBoat's flowerpot
 * steps), and dried (bit 0x80 of the second)
 */
static const char *pot_stage(const u8 *ext)
{
	static const char *const stage[] = {
		"Empty",	 "Sown",    "Sprouting", "Sprouting",
		"Wants crystal", "Growing", "Growing",	 "Wants crystal",
		"Growing",	 "Budding", "Mature",	 "Withered",
	};

	if (ext[1] & 0x80)
		return "Dried";
	return ext[0] < ARRAY_SIZE(stage) ? stage[ext[0]] : "";
}

enum { POT_ADD, POT_EXAMINE, POT_HARVEST, POT_UPROOT, POT_DRY, POT_ROWS };
#define POT_EMPTY 0
#define POT_MATURE 10
#define POT_WITHERED 11
#define FIRST_CRYSTAL 4096
#define LAST_CRYSTAL 4103
/* the seeds a pot takes (LandSandBoat's getPlantFromSeed) */
static const u16 g_seeds[] = { 572, 573, 574, 575, 1236, 1237, 1238, 2235 };

/* a seed or crystal in our safes, the ones a pot takes, by bag and slot */
static int pot_items(void)
{
	static const u8 safes[] = { MOG_SAFE, MOG_SAFE2 };
	int n = 0;

	for (size_t s = 0; s < ARRAY_SIZE(safes); ++s) {
		for (int k = 1; k < XI_BAG_SLOTS; ++k) {
			u16 id = g_zone.bag[safes[s]][k].id;
			int ok = id >= FIRST_CRYSTAL && id <= LAST_CRYSTAL;

			for (size_t i = 0; i < ARRAY_SIZE(g_seeds); ++i)
				ok |= id == g_seeds[i];
			if (ok)
				g_furn_list[n++] = (u16)(safes[s] << 8 | k);
		}
	}
	return n;
}

static int pot_row_open(int k)
{
	const struct xi_item *it = &g_zone.bag[g_pot >> 8][g_pot & 0xff];
	int step = it->ext[0];

	switch (k) {
	case POT_HARVEST:
		return step == POT_MATURE;
	case POT_UPROOT:
	case POT_EXAMINE:
		return step != POT_EMPTY;
	case POT_DRY:
		return step > 1 && step < POT_WITHERED && !(it->ext[1] & 0x80);
	}
	return 1;
}

/* a job's level (0x01B), 0 for one not had */
static u8 job_level(int job)
{
	return g_zone.job_info[0x49 + job - 1];
}

static int mog_count(void)
{
	int n = 0;

	switch (g_mog) {
	case MOG_TOP:
		return MOG_ROWS;
	case MOG_STORAGE:
		for (int b = 1; b < XI_BAGS; ++b)
			if (g_bag_name[b][0] && g_zone.bag_size[b])
				g_mog_bags[n++] = (u8)b;
		return n;
	case MOG_JOBS:
	case DOOR_ASK:
		return 2;
	case MOG_JOB_LIST:
		return JOBS_LONG;
	case DOOR_AREA:
		return 4;
	case DOOR_TOWN:
		mog_town(&n);
		return n + 1;
	case CHECK_GEAR:
		return 17;
	case BAZAAR_LIST:
		return g_zone.nbazaar;
	case DBOX_LIST:
		return XI_DBOX;
	case DBOX_PICK:
		return inventory(g_dbox_inv);
	case LAYOUT_LIST:
		return furn_list(0);
	case LAYOUT_PLACE:
		return 3;
	case GARDEN_POTS:
		return furn_list(1);
	case GARDEN_DO:
		return POT_ROWS;
	case GARDEN_ITEM:
		return pot_items();
	}
	return 0;
}

static int mog_row_open(int k)
{
	int n;

	switch (g_mog) {
	case MOG_TOP:
		/*
		 * a visitor's Moogle keeps its master's: the server takes
		 * Layout, Gardening and Open Mog only in our own
		 */
		return k != MOG_ROWS - 1 &&
		       (!g_zone.mog_host || k < MOG_ROW_GARDEN);
	case GARDEN_DO:
		return pot_row_open(k);
	case MOG_JOB_LIST:
		return job_level(k + 1) > 0;
	case DOOR_AREA:
		return k < 2 ||
		       (k == 2 && (g_zone.mog_upstairs || g_zone.mog_2f)) ||
		       (k == 3 && mog_town(&n));
	}
	return 1;
}

static void mog_row(int k, struct row *r)
{
	static const char *const area[] = {
		"Stay in your room.",
		"Area you entered from.",
		"Change floors.",
		"Select an area to exit to.",
	};
	const struct xi_stats *st = &g_zone.stats;
	const char *const *town;
	int n;

	switch (g_mog) {
	case MOG_TOP:
		snprintf(r->left, sizeof(r->left), "%s", g_mog_rows[k]);
		if (k == MOG_ROW_OPEN)
			snprintf(r->right, sizeof(r->right), "%s",
				 g_zone.mog_open ? "Open" : "Shut");
		break;
	case LAYOUT_LIST: {
		const struct xi_item *it = furn_item(k);

		snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
		if (it->ext[1] & FURN_INSTALLED)
			snprintf(r->right, sizeof(r->right), "%s",
				 it->ext[1] & FURN_UPSTAIRS ? "Upstairs" :
							      "Placed");
		r->icon = it->id;
		break;
	}
	case LAYOUT_PLACE: {
		const struct xi_item *it = &g_zone.bag[g_lay.bag][g_lay.slot];
		const struct furn_entry *e = furn_entry(it->id);
		int wall = e && e->flags & FURN_WALL;

		if (k == 0) {
			snprintf(r->left, sizeof(r->left), "%s",
				 wall ? "Wall place" : "Column, row");
			if (wall)
				snprintf(r->right, sizeof(r->right), "%u",
					 g_lay.ext[6] + 1);
			else
				snprintf(r->right, sizeof(r->right), "%u, %u",
					 g_lay.ext[6], g_lay.ext[8]);
		} else if (k == 1) {
			snprintf(r->left, sizeof(r->left), "Turned");
			snprintf(r->right, sizeof(r->right), "%u",
				 g_lay.ext[9] * 90);
		} else {
			const char *why = e ? furn_why(e) :
					      "It won't fit here.";

			snprintf(r->left, sizeof(r->left), "%s",
				 why ? why : "It fits here.");
			if (why)
				r->colour = UI_GREY;
		}
		break;
	}
	case GARDEN_POTS: {
		const struct xi_item *it = furn_item(k);

		snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
		snprintf(r->right, sizeof(r->right), "%s", pot_stage(it->ext));
		r->icon = it->id;
		break;
	}
	case GARDEN_DO: {
		static const char *const what[POT_ROWS] = {
			"Plant seeds, or use a crystal",
			"Examine",
			"Harvest",
			"Uproot",
			"Dry",
		};

		snprintf(r->left, sizeof(r->left), "%s", what[k]);
		break;
	}
	case GARDEN_ITEM: {
		const struct xi_item *it = furn_item(k);

		snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
		if (it->count > 1)
			snprintf(r->right, sizeof(r->right), "x%lu",
				 (unsigned long)it->count);
		r->icon = it->id;
		break;
	}
	case MOG_STORAGE:
		snprintf(r->left, sizeof(r->left), "%s",
			 g_bag_name[g_mog_bags[k]]);
		snprintf(r->right, sizeof(r->right), "%d/%d",
			 g_zone.bag_size[g_mog_bags[k]] - 1 -
				 bag_free(g_mog_bags[k]),
			 g_zone.bag_size[g_mog_bags[k]] - 1);
		break;
	case MOG_JOBS:
		snprintf(r->left, sizeof(r->left), "%s",
			 k ? "Support Job" : "Main Job");
		snprintf(r->right, sizeof(r->right), "%s",
			 job_long(k ? st->sub_job : st->job));
		break;
	case MOG_JOB_LIST:
		snprintf(r->left, sizeof(r->left), "%s", g_job_long[k + 1]);
		snprintf(r->right, sizeof(r->right), "L.%u", job_level(k + 1));
		if (k + 1 == (g_mog_main ? st->job : st->sub_job))
			r->colour = UI_GOLD;
		break;
	case DOOR_ASK:
		snprintf(r->left, sizeof(r->left), "%s", k ? "No" : "Yes");
		break;
	case DOOR_AREA:
		snprintf(r->left, sizeof(r->left), "%s", area[k]);
		break;
	case DOOR_TOWN:
		town = mog_town(&n);
		snprintf(r->left, sizeof(r->left), "%s",
			 k < n ? town[k] : "Mog Garden.");
		if (k == n)
			r->colour = MOG_GARDEN_COLOUR;
		break;
	case CHECK_GEAR:
		check_row(k, r);
		break;
	case BAZAAR_LIST: {
		const struct xi_bazaar_item *b = &g_zone.bazaar[k];

		if (b->count > 1)
			snprintf(r->left, sizeof(r->left), "%s x%lu",
				 item_name(b->item), (unsigned long)b->count);
		else
			snprintf(r->left, sizeof(r->left), "%s",
				 item_name(b->item));
		snprintf(r->right, sizeof(r->right), "%lu gil",
			 (unsigned long)b->price);
		r->icon = b->item;
		if (!b->count)
			r->colour = UI_GREY;
		break;
	}
	case DBOX_LIST: {
		const struct xi_dbox_slot *d = &g_zone.dbox[k];

		if (!d->item) {
			snprintf(r->left, sizeof(r->left), "-");
			r->colour = UI_GREY;
			break;
		}
		if (d->count > 1)
			snprintf(r->left, sizeof(r->left), "%s x%lu",
				 item_name(d->item), (unsigned long)d->count);
		else
			snprintf(r->left, sizeof(r->left), "%s",
				 item_name(d->item));
		if (g_zone.dbox_open == XI_DBOX_OUT)
			snprintf(r->right, sizeof(r->right), "%s%s", d->who,
				 d->sent ? " (sent)" : "");
		else
			snprintf(r->right, sizeof(r->right), "%s", d->who);
		r->icon = d->item;
		break;
	}
	case DBOX_PICK: {
		const struct xi_item *it = &g_zone.bag[0][g_dbox_inv[k]];

		snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
		if (it->count > 1)
			snprintf(r->right, sizeof(r->right), "x%lu",
				 (unsigned long)it->count);
		r->icon = it->id;
		break;
	}
	}
	if (!mog_row_open(k))
		r->colour = UI_GREY;
}

static void show_mog(void)
{
	static const char *const title[] = {
		[MOG_TOP] = "Moogle",
		[MOG_STORAGE] = "Storage",
		[MOG_JOBS] = "Change Jobs",
		[MOG_JOB_LIST] = "Select the job you want to change to.",
		[DOOR_ASK] = "Exit your Mog House?",
		[DOOR_AREA] = "Which area do you want to exit to?",
		[DOOR_TOWN] = "Which area do you want to exit to?",
	};

	if (!g_ui || !g_mog) {
		page_closed();
		return;
	}
	if (g_mog == CHECK_GEAR) {
		page_list(name_of(g_zone.inspect.id), g_zone.inspect.linkshell,
			  mog_count(), g_mog_at, g_mog_top, mog_row, "",
			  "B: back");
		return;
	}
	if (g_mog == BAZAAR_LIST) {
		char corner[24];

		snprintf(corner, sizeof(corner), "%lu gil",
			 (unsigned long)g_zone.bag[0][0].count);
		page_list(name_of(g_bazaar_of), corner, mog_count(), g_mog_at,
			  g_mog_top, mog_row, "Nothing for sale.",
			  "A: buy one  B: back");
		return;
	}
	if (g_mog == DBOX_LIST && g_zone.dbox_open == XI_DBOX_OUT) {
		page_list("Delivery Box: Send", "", mog_count(), g_mog_at,
			  g_mog_top, mog_row, "",
			  "A: send, or take back  Y: received  B: back");
		return;
	}
	if (g_mog == DBOX_LIST) {
		page_list("Delivery Box", g_zone.dbox_open ? "" : "Opening",
			  mog_count(), g_mog_at, g_mog_top, mog_row, "",
			  "A: take  SELECT: return  Y: send  B: back");
		return;
	}
	if (g_mog == DBOX_PICK) {
		page_list("Send what?", "", mog_count(), g_mog_at, g_mog_top,
			  mog_row, "Nothing to send.", "A: send  B: back");
		return;
	}
	if (g_mog == LAYOUT_LIST) {
		page_list("Layout", "", mog_count(), g_mog_at, g_mog_top,
			  mog_row, "No furniture in the Mog Safes.",
			  "A: place  Y: put away  B: done");
		return;
	}
	if (g_mog == LAYOUT_PLACE) {
		const struct furn_entry *e =
			furn_entry(g_zone.bag[g_lay.bag][g_lay.slot].id);

		page_list(item_name(g_zone.bag[g_lay.bag][g_lay.slot].id), "",
			  mog_count(), g_mog_at, 0, mog_row, "",
			  e && e->flags & FURN_WALL ?
				  "D-pad: wall place  A: place  B: back" :
				  "D-pad: move  L/R: turn  A: place  B: back");
		return;
	}
	if (g_mog == GARDEN_POTS) {
		page_list("Gardening", "", mog_count(), g_mog_at, g_mog_top,
			  mog_row, "No gardening pot is placed.",
			  "A: choose  B: back");
		return;
	}
	if (g_mog == GARDEN_DO) {
		page_list(item_name(g_zone.bag[g_pot >> 8][g_pot & 0xff].id),
			  pot_stage(g_zone.bag[g_pot >> 8][g_pot & 0xff].ext),
			  mog_count(), g_mog_at, g_mog_top, mog_row, "",
			  "A: choose  B: back");
		return;
	}
	if (g_mog == GARDEN_ITEM) {
		page_list("Give it what?", "", mog_count(), g_mog_at, g_mog_top,
			  mog_row, "No seeds or crystals in the Mog Safes.",
			  "A: give  B: back");
		return;
	}
	page_list(title[g_mog], "", mog_count(), g_mog_at, g_mog_top, mog_row,
		  "", "A: choose  B: back");
}

static void mog_go(int page, int at)
{
	g_mog = page;
	g_mog_at = at;
	g_mog_top = 0;
	list_move(0, mog_count(), PAGE_ROWS, &g_mog_at, &g_mog_top);
	show_mog();
}

static void mog_close(void)
{
	if (g_mog == DBOX_LIST || g_mog == DBOX_PICK)
		xi_zone_dbox_open(&g_zone, 0);
	if (g_mog == LAYOUT_LIST || g_mog == LAYOUT_PLACE)
		lay_done();
	g_mog = 0;
	page_closed();
}

/* the door's first page: a question when it opens on one place only */
static void door_open(void)
{
	int n;

	g_menu = 0;
	/* a visitor leaves by the way in only (LandSandBoat's 0x05E) */
	if (!g_zone.mog_host &&
	    (g_zone.mog_upstairs || g_zone.mog_2f || mog_town(&n)))
		mog_go(DOOR_AREA, 0);
	else
		mog_go(DOOR_ASK, 1);
}

static void mog_leave(int mode)
{
	xi_zone_mog_exit(&g_zone, (u8)mode);
	log_line("leave the Mog House: %d\n", mode);
	mog_close();
}

static void mog_choose(void)
{
	int k = g_mog_at, n;

	if (!mog_row_open(k)) {
		/* a job not had, or a choice not open, does nothing */
		if (g_mog == MOG_TOP)
			say_long(g_zone.mog_host && k != MOG_ROWS - 1 ?
					 "Only in your own Mog House." :
					 "Not on the 3DS yet.");
		return;
	}
	switch (g_mog) {
	case MOG_TOP:
		if (k == MOG_ROW_STORAGE) {
			mog_go(MOG_STORAGE, 0);
		} else if (k == MOG_ROW_DBOX) {
			xi_zone_dbox_open(&g_zone, XI_DBOX_IN);
			mog_go(DBOX_LIST, 0);
		} else if (k == MOG_ROW_GARDEN) {
			mog_go(GARDEN_POTS, 0);
		} else if (k == MOG_ROW_LAYOUT && g_zone.mog_open) {
			/* the server takes no layout while visitors may come */
			say_long("Shut the Mog House to visitors first.");
		} else if (k == MOG_ROW_LAYOUT) {
			mog_go(LAYOUT_LIST, 0);
		} else if (k == MOG_ROW_OPEN) {
			xi_zone_mog_open(&g_zone, !g_zone.mog_open);
			log_line("mog house %s\n",
				 g_zone.mog_open ? "shut" : "open");
			mog_close();
		} else {
			mog_go(MOG_JOBS, 0);
		}
		break;
	case MOG_STORAGE:
		g_mog = 0;
		bags_open();
		g_bag = g_mog_bags[k];
		bag_list();
		show_bags();
		break;
	case MOG_JOBS:
		g_mog_main = !k;
		mog_go(MOG_JOB_LIST,
		       (g_mog_main ? g_zone.stats.job : g_zone.stats.sub_job) -
			       1);
		break;
	case MOG_JOB_LIST:
		xi_zone_job(&g_zone, g_mog_main ? (u8)(k + 1) : 0,
			    g_mog_main ? 0 : (u8)(k + 1));
		log_line("change %s job to %d\n", g_mog_main ? "main" : "sub",
			 k + 1);
		mog_close();
		break;
	case DOOR_ASK:
		if (k == 0)
			mog_leave(0);
		else
			mog_close();
		break;
	case DOOR_AREA:
		if (k == 0)
			mog_close();
		else if (k == 1)
			mog_leave(0);
		else if (k == 2)
			mog_leave(g_zone.mog_upstairs ? DOWNSTAIRS_MODE :
							UPSTAIRS_MODE);
		else
			mog_go(DOOR_TOWN, 0);
		break;
	case DOOR_TOWN:
		mog_town(&n);
		mog_leave(k < n ? k + 1 : MOG_GARDEN_MODE);
		break;
	case BAZAAR_LIST:
		if (k < g_zone.nbazaar && g_zone.bazaar[k].count) {
			xi_zone_bazaar_buy(&g_zone, g_zone.bazaar[k].slot, 1);
			log_line("bazaar buy slot %u\n", g_zone.bazaar[k].slot);
		}
		break;
	case DBOX_LIST:
		if (g_zone.dbox_open == XI_DBOX_OUT && !g_zone.dbox[k].item) {
			g_dbox_slot = k;
			mog_go(DBOX_PICK, 0);
			break;
		}
		xi_zone_dbox_take(&g_zone, k);
		log_line("delivery box take slot %d\n", k);
		break;
	case DBOX_PICK:
		dbox_send(g_dbox_inv[k]);
		mog_go(DBOX_LIST, g_dbox_slot);
		break;
	case LAYOUT_LIST:
		lay_start(k);
		g_lay.row = k;
		mog_go(LAYOUT_PLACE, 0);
		break;
	case GARDEN_POTS:
		g_pot = g_furn_list[k];
		mog_go(GARDEN_DO, 0);
		break;
	case GARDEN_DO: {
		const struct xi_item *it =
			&g_zone.bag[g_pot >> 8][g_pot & 0xff];
		u8 bag = (u8)(g_pot >> 8), slot = (u8)(g_pot & 0xff);

		if (k == POT_ADD) {
			mog_go(GARDEN_ITEM, 0);
			break;
		}
		if (k == POT_EXAMINE)
			xi_zone_pot_examine(&g_zone, it->id, bag, slot);
		else if (k == POT_DRY)
			xi_zone_pot_dry(&g_zone, it->id, bag, slot);
		else
			xi_zone_pot_crop(&g_zone, it->id, bag, slot,
					 k == POT_UPROOT);
		log_line("gardening: pot %u, %d\n", it->id, k);
		mog_close();
		break;
	}
	case GARDEN_ITEM: {
		const struct xi_item *pot =
			&g_zone.bag[g_pot >> 8][g_pot & 0xff];
		const struct xi_item *it = furn_item(k);

		xi_zone_pot_add(&g_zone, pot->id, (u8)(g_pot >> 8),
				(u8)(g_pot & 0xff), it->id,
				(u8)(g_furn_list[k] >> 8),
				(u8)(g_furn_list[k] & 0xff));
		log_line("gardening: pot %u given %u\n", pot->id, it->id);
		mog_close();
		break;
	}
	}
}

static void mog_pad(u32 down)
{
	if (!down)
		return;
	if (g_mog == LAYOUT_PLACE) {
		if (down & KEY_A && lay_place()) {
			g_lay.on = 0;
			mog_go(LAYOUT_LIST, g_lay.row);
		} else if (down & KEY_B) {
			g_lay.on = 0;
			mog_go(LAYOUT_LIST, g_lay.row);
		} else {
			lay_pad(down);
			show_mog();
		}
		return;
	}
	list_move(down, mog_count(), PAGE_ROWS, &g_mog_at, &g_mog_top);
	if (down & KEY_Y && g_mog == LAYOUT_LIST && g_mog_at < mog_count()) {
		const struct xi_item *it = furn_item(g_mog_at);

		if (it->ext[1] & FURN_INSTALLED) {
			xi_zone_furn_remove(&g_zone, it->id,
					    (u8)(g_furn_list[g_mog_at] >> 8),
					    (u8)(g_furn_list[g_mog_at] & 0xff));
			log_line("layout: item %u put away\n", it->id);
			g_lay.changed = 1;
		}
		show_mog();
		return;
	}
	if (down & KEY_Y && g_mog == DBOX_LIST) {
		/* the other box: the server opens one at a time */
		xi_zone_dbox_open(&g_zone, g_zone.dbox_open == XI_DBOX_OUT ?
						   XI_DBOX_IN :
						   XI_DBOX_OUT);
		g_mog_at = g_mog_top = 0;
	} else if (down & KEY_SELECT && g_mog == DBOX_LIST) {
		xi_zone_dbox_return(&g_zone, g_mog_at);
	} else if (down & KEY_A) {
		mog_choose();
	} else if (down & KEY_B) {
		if (g_mog == DBOX_LIST) {
			xi_zone_dbox_open(&g_zone, 0);
			mog_go(MOG_TOP, MOG_ROW_DBOX);
		} else if (g_mog == DBOX_PICK) {
			mog_go(DBOX_LIST, g_dbox_slot);
		} else if (g_mog == LAYOUT_LIST) {
			lay_done();
			mog_go(MOG_TOP, MOG_ROW_LAYOUT);
		} else if (g_mog == GARDEN_POTS) {
			mog_go(MOG_TOP, MOG_ROW_GARDEN);
		} else if (g_mog == GARDEN_DO) {
			mog_go(GARDEN_POTS, 0);
		} else if (g_mog == GARDEN_ITEM) {
			mog_go(GARDEN_DO, POT_ADD);
		} else if (g_mog == MOG_STORAGE || g_mog == MOG_JOBS) {
			mog_go(MOG_TOP, g_mog == MOG_JOBS ? MOG_ROW_JOBS : 0);
		} else if (g_mog == MOG_JOB_LIST) {
			mog_go(MOG_JOBS, !g_mog_main);
		} else if (g_mog == DOOR_TOWN) {
			mog_go(DOOR_AREA, 3);
		} else {
			mog_close();
		}
		return;
	}
	if (g_mog)
		show_mog();
}

/* the Layout and Gardening pages made again as the server moves items */
static void mog_watch(void)
{
	static u32 bag;

	if (g_zone.bag_changes == bag)
		return;
	bag = g_zone.bag_changes;
	if (g_mog == LAYOUT_LIST || g_mog == GARDEN_POTS ||
	    g_mog == GARDEN_DO || g_mog == GARDEN_ITEM) {
		list_move(0, mog_count(), PAGE_ROWS, &g_mog_at, &g_mog_top);
		show_mog();
	}
}

static void mog_touch(int px, int py)
{
	int k = page_row_at(px, py, mog_count(), g_mog_top);

	if (k < 0)
		return;
	if (k == g_mog_at) {
		mog_pad(KEY_A);
		return;
	}
	g_mog_at = k;
	show_mog();
}

/*
 * A checked player's page (0x0C9): their jobs, then what they wear in
 * each slot, with the game's slot names
 */
static void check_row(int k, struct row *r)
{
	const struct xi_inspect *t = &g_zone.inspect;
	u16 item;

	if (k == 0) {
		snprintf(r->left, sizeof(r->left), "Jobs");
		if (t->level && t->sub_level)
			snprintf(r->right, sizeof(r->right), "%s%u/%s%u",
				 job_name(t->job), t->level,
				 job_name(t->sub_job), t->sub_level);
		else if (t->level)
			snprintf(r->right, sizeof(r->right), "%s%u",
				 job_name(t->job), t->level);
		return;
	}
	item = t->gear[k - 1];
	snprintf(r->left, sizeof(r->left), "%s", item ? item_name(item) : "-");
	snprintf(r->right, sizeof(r->right), "%s", g_slot_name[k - 1]);
	r->icon = item;
	if (!item)
		r->colour = UI_GREY;
}

/* a player's bazaar looked at: its page, made again as its items come */
static void bazaar_open(int i)
{
	g_bazaar_of = g_zone.entity[i].id;
	xi_zone_bazaar_view(&g_zone, g_bazaar_of, (u16)i);
	g_menu = 0;
	mog_go(BAZAAR_LIST, 0);
}

static void bazaar_news(void)
{
	static u32 seen, bought;

	if (g_zone.bazaar_changes != seen) {
		seen = g_zone.bazaar_changes;
		if (g_mog == BAZAAR_LIST)
			show_mog();
	}
	if (g_zone.bazaar_buys != bought) {
		bought = g_zone.bazaar_buys;
		say_long(g_zone.bazaar_result == 0 ? "You buy it." :
			 g_zone.bazaar_result == 2 ? "It is sold out." :
						     "You could not buy it.");
	}
}

/*
 * Widescan's page: what the last scan found, nearest first, each its
 * name from the zone's list (<zone>.npc, by index), a monster's level,
 * and how far and which way it is from where we stand now. Its places
 * are from where we stood when the scan came.
 */
static float g_scan_from[2];

static void scan_at(const struct xi_scan *s, float *x, float *z)
{
	*x = g_scan_from[0] + s->dx;
	*z = g_scan_from[1] + s->dz;
}

static float scan_far(const struct xi_scan *s)
{
	float x, z;

	scan_at(s, &x, &z);
	return hypotf(x - g_me[0], z - g_me[2]);
}

/* the scan's entries nearest first, as places in g_zone.scan */
static int scan_order(int *out)
{
	int n = 0;

	for (int i = 0; i < g_zone.nscan; ++i) {
		int at = n;
		float far = scan_far(&g_zone.scan[i]);

		while (at > 0 && scan_far(&g_zone.scan[out[at - 1]]) > far) {
			out[at] = out[at - 1];
			--at;
		}
		out[at] = i;
		++n;
	}
	return n;
}

/*
 * the zone's own name for what is at index, as names() prefers it (the
 * server's has underscores: "Field_Manual"); else the server's
 */
static const char *scan_name(u16 index)
{
	/* an NPC's or a monster's id: 0x01000000, the zone, the index */
	const char *name =
		npc_name(0x01000000u | (u32)g_zone.zone << 12 | index);

	if (name && name[0])
		return name;
	if (index < XI_ENTITIES && g_zone.entity[index].id &&
	    g_zone.entity[index].name[0])
		return g_zone.entity[index].name;
	return "?";
}

static void scan_row(int k, struct row *r)
{
	int at[XI_SCANS];
	const struct xi_scan *s;
	float x, z;

	if (k >= scan_order(at))
		return;
	s = &g_zone.scan[at[k]];
	scan_at(s, &x, &z);
	snprintf(r->left, sizeof(r->left), "%s", scan_name(s->index));
	if (s->kind == 2 && s->level)
		snprintf(r->right, sizeof(r->right), "Lv.%u  %.0f' %s",
			 s->level, scan_far(s), way_point(x, z));
	else
		snprintf(r->right, sizeof(r->right), "%.0f' %s", scan_far(s),
			 way_point(x, z));
	r->colour = s->index == g_zone.track ? UI_GOLD :
		    s->kind == 2	     ? HURT_COLOUR :
		    s->kind == 1	     ? 0x90E890FFu :
					       UI_WHITE;
}

static void page_scan(void)
{
	char corner[16];

	snprintf(corner, sizeof(corner), "%u", g_zone.nscan);
	page_list("Widescan", corner, g_zone.nscan, g_main_at, g_main_top,
		  scan_row,
		  g_zone.scan_none ? "You can't use widescan." : "Scanning",
		  "A: track  Y: scan again  B: back");
}

/* A tracks the entry under the cursor, or stops; Y scans again */
static void scan_pad(u32 down)
{
	int at[XI_SCANS];
	u16 index;

	if (down & KEY_Y) {
		xi_zone_widescan(&g_zone);
		return;
	}
	if (g_main_at >= scan_order(at))
		return;
	index = g_zone.scan[at[g_main_at]].index;
	xi_zone_track(&g_zone, index == g_zone.track ? 0 : index);
	log_line("track %u\n", g_zone.track);
}

static void scan_news(void)
{
	static u32 scans, tracks;

	if (g_zone.scans == scans && g_zone.tracks == tracks)
		return;
	if (g_zone.scans != scans) {
		g_scan_from[0] = g_me[0];
		g_scan_from[1] = g_me[2];
	}
	scans = g_zone.scans;
	tracks = g_zone.tracks;
	if (g_main == MAIN_SCAN)
		show_main();
}

/* the tracked one at the top: its name, how far and which way */
static void track_draw(void)
{
	char s[64];
	float w;

	if (!g_zone.track)
		return;
	snprintf(s, sizeof(s), "%s  %.0f' %s", scan_name(g_zone.track),
		 hypotf(g_zone.track_x - g_me[0], g_zone.track_z - g_me[2]),
		 way_point(g_zone.track_x, g_zone.track_z));
	w = ui_small_width(s) + 12;
	hud_box((UI_TOP_W - w) / 2, 26, w, 20, 0);
	ui_print_small((UI_TOP_W - w) / 2 + 6, 29, s, UI_GOLD);
}

/*
 * The blacklist, as the game's /blacklist: alone it lists them (A takes
 * one off); "add name" or "delete name" changes it. The target menu
 * puts a player on it too. What they say is not shown.
 */
static int blacklisted(const char *name)
{
	for (int k = 0; k < g_zone.nblack; ++k)
		if (!strcasecmp(g_zone.black[k].name, name))
			return 1;
	return 0;
}

static void blacklist_command(const char *what)
{
	const char *name = strchr(what, ' ');
	int add = !strncmp(what, "add ", 4);

	if (!what[0]) {
		if (!g_main)
			open_main();
		page_leave();
		page_enter(MAIN_BLACK);
		g_main_at = g_main_top = 0;
		show_main();
		return;
	}
	if (!name || !(add || !strncmp(what, "delete ", 7))) {
		say_long("/blacklist add Name, or /blacklist delete Name");
		return;
	}
	while (*name == ' ')
		++name;
	for (int k = 0; !add && k < g_zone.nblack; ++k)
		if (!strcasecmp(g_zone.black[k].name, name)) {
			xi_zone_blacklist(&g_zone, g_zone.black[k].id, name, 0);
			return;
		}
	xi_zone_blacklist(&g_zone, 0, name, add);
}

static void black_row(int k, struct row *r)
{
	if (k < g_zone.nblack)
		snprintf(r->left, sizeof(r->left), "%s", g_zone.black[k].name);
}

static void page_black(void)
{
	char corner[16];

	snprintf(corner, sizeof(corner), "%u", g_zone.nblack);
	page_list("Blacklist", corner, g_zone.nblack, g_main_at, g_main_top,
		  black_row, "No one.", "A: take off  B: back  X: close");
}

static void black_news(void)
{
	static u32 seen, failed;

	if (g_zone.black_failed != failed) {
		failed = g_zone.black_failed;
		say_long("The blacklist could not be changed.");
	}
	if (g_zone.black_changes == seen)
		return;
	seen = g_zone.black_changes;
	if (g_main == MAIN_BLACK) {
		if (g_main_at >= g_zone.nblack)
			g_main_at = g_zone.nblack ? g_zone.nblack - 1 : 0;
		show_main();
	}
}

/*
 * Mounts: those we may call are bits of 0x0AE, mount n named by key
 * item 3072 + n ("Chocobo companion"). On ourselves the target menu
 * offers Mount, which lists them, or Dismount while we ride.
 */
#define MOUNT_KEY_ITEMS 3072

/* the mounts we know, in order, and how many */
static int mounts_known(u8 *out)
{
	int n = 0;

	for (int k = 0; k < 64; ++k)
		if (g_zone.mounts[k / 8] >> (k % 8) & 1)
			out[n++] = (u8)k;
	return n;
}

static int mount_count(void)
{
	u8 m[64];

	return mounts_known(m);
}

/* a mount's name: its key item's, from its first letter on */
static const char *mount_name(int k)
{
	const char *s = name_in(&g_key_item_names, (u16)(MOUNT_KEY_ITEMS + k));

	while (*s && !((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z')))
		++s;
	return s;
}

static void mount_row(int k, struct row *r)
{
	u8 m[64];

	if (k < mounts_known(m))
		snprintf(r->left, sizeof(r->left), "%s", mount_name(m[k]));
}

static void page_mounts(void)
{
	page_list("Mounts", "", mount_count(), g_main_at, g_main_top, mount_row,
		  "", "A: call  B: back  X: close");
}

/*
 * /mount: the mount we know whose name starts with name ("chocobo"
 * calls the Chocobo companion), or with no name the list of them
 */
static void mount_named(const char *name)
{
	u8 m[64];
	int n = mounts_known(m);

	if (!*name) {
		open_main();
		page_leave();
		page_enter(MAIN_MOUNTS);
		g_main_at = g_main_top = 0;
		show_main();
		return;
	}
	for (int k = 0; k < n; ++k)
		if (!strncasecmp(mount_name(m[k]), name, strlen(name))) {
			xi_zone_use(&g_zone, g_login.character,
				    g_zone.self_index, XI_MOUNT, m[k]);
			log_line("mount %u\n", m[k]);
			return;
		}
	chat_line(0, "You do not have that mount.");
}

static void mount_call(void)
{
	u8 m[64];

	if (g_main_at >= mounts_known(m))
		return;
	xi_zone_use(&g_zone, g_login.character, g_zone.self_index, XI_MOUNT,
		    m[g_main_at]);
	log_line("mount %u\n", m[g_main_at]);
	shut_main();
}

/*
 * /sea, from the search server: with nothing more, the players in our
 * zone; "all", anywhere; else those whose names start so. The page lists
 * each with their zone and jobs (none for the anonymous), and A begins a
 * tell to one.
 */
static void search_players(const char *what)
{
	search_unity(what, 0);
}

/* the search, of a Unity's members when unity is its leader (Unity Lists) */
static void search_unity(const char *what, int unity)
{
	char err[96];
	int all = unity || !strcmp(what, "all");

	g_nsea = xi_search_players(&g_login, all || !what[0] ? NULL : what,
				   all || what[0] ? -1 : g_zone.zone, unity,
				   g_sea, SEA_MOST, &g_sea_total, err,
				   sizeof(err));
	log_line("sea %s (unity %d): %d of %d\n", what, unity, g_nsea,
		 g_sea_total);
	if (g_nsea < 0) {
		g_nsea = 0;
		say_long(err);
		return;
	}
	if (!g_main)
		open_main();
	page_leave();
	page_enter(MAIN_SEA);
	g_main_at = g_main_top = 0;
	show_main();
}

static void sea_row(int k, struct row *r)
{
	const struct xi_seek *s = &g_sea[k];

	snprintf(r->left, sizeof(r->left), "%s  %s", s->name,
		 map_zone_name(s->zone));
	if (s->flags & 0x4000) {
		r->colour = UI_GREY;
		return;
	}
	if (s->sub_level)
		snprintf(r->right, sizeof(r->right), "%s%u/%s%u",
			 job_name(s->job), s->level, job_name(s->sub_job),
			 s->sub_level);
	else
		snprintf(r->right, sizeof(r->right), "%s%u", job_name(s->job),
			 s->level);
}

static void page_sea(void)
{
	char corner[24];

	snprintf(corner, sizeof(corner), "%d found", g_sea_total);
	page_list("Search", corner, g_nsea, g_main_at, g_main_top, sea_row,
		  "No one found.", "A: tell  B: back  X: close");
}

static void sea_tell(void)
{
	if (g_main_at >= g_nsea)
		return;
	snprintf(g_tell_to, sizeof(g_tell_to), "%s", g_sea[g_main_at].name);
	shut_main();
	say_line();
}

/*
 * Equipment sets, as the game's (kept by the client, not the server):
 * each the item in each of the 16 slots, kept for each character in
 * NOTES_DIR/<its id>.eqs. A wears a set from the inventory and the
 * wardrobes, Y keeps what we wear as the set, SELECT locks how we look
 * to it; the last row lets the lockstyle go.
 */
static u16 g_sets[SETS][16];
static u32 g_sets_of = 0xFFFFFFFFu;

static void sets_path(char *path, size_t size)
{
	snprintf(path, size, NOTES_DIR "/%lu.eqs",
		 (unsigned long)(g_zone.login ? g_zone.login->character : 0));
}

static void sets_load(void)
{
	u32 who = g_zone.login ? g_zone.login->character : 0;
	char path[64];
	size_t size = 0;
	u8 *f;

	if (who == g_sets_of)
		return;
	g_sets_of = who;
	memset(g_sets, 0, sizeof(g_sets));
	sets_path(path, sizeof(path));
	f = read_all(path, &size, 0);
	if (f && size == sizeof(g_sets))
		memcpy(g_sets, f, sizeof(g_sets));
	free(f);
}

static void sets_save(void)
{
	char path[64];
	FILE *f;

	mkdir(NOTES_DIR, 0777);
	sets_path(path, sizeof(path));
	f = fopen(path, "wb");
	if (!f)
		return;
	fwrite(g_sets, sizeof(g_sets), 1, f);
	fclose(f);
}

static int set_size(int s)
{
	int n = 0;

	for (int k = 0; k < 16; ++k)
		n += g_sets[s][k] != 0;
	return n;
}

/* a set's pieces where we hold them, each found once; how many */
static int set_pieces(int s, struct xi_set_piece *out)
{
	u8 taken[ARRAY_SIZE(g_gear_bags)][XI_BAG_SLOTS] = { { 0 } };
	int n = 0;

	for (int k = 0; k < 16; ++k) {
		int found = 0;

		for (size_t b = 0;
		     g_sets[s][k] && !found && b < ARRAY_SIZE(g_gear_bags); ++b)
			for (int i = 1; i < XI_BAG_SLOTS && !found; ++i) {
				u8 bag = g_gear_bags[b];

				if (g_zone.bag[bag][i].id != g_sets[s][k] ||
				    taken[b][i])
					continue;
				taken[b][i] = 1;
				out[n].slot = (u8)i;
				out[n].bag = bag;
				out[n].kind = (u8)k;
				out[n++].item = g_sets[s][k];
				found = 1;
			}
	}
	return n;
}

static void set_row(int k, struct row *r)
{
	if (k == SETS) {
		snprintf(r->left, sizeof(r->left), "Lockstyle off");
		return;
	}
	snprintf(r->left, sizeof(r->left), "Set %d%s%s", k + 1,
		 g_sets[k][0] ? ": " : "",
		 g_sets[k][0] ? item_name(g_sets[k][0]) : "");
	if (!set_size(k)) {
		snprintf(r->right, sizeof(r->right), "-");
		r->colour = UI_GREY;
		return;
	}
	snprintf(r->right, sizeof(r->right), "%d pieces", set_size(k));
}

static void page_sets(void)
{
	sets_load();
	page_list("Equipment Sets", "", SETS + 1, g_main_at, g_main_top,
		  set_row, "",
		  g_main_at == SETS ?
			  "A: let the lockstyle go  B: back" :
			  "A: wear  Y: keep worn  SELECT: lockstyle");
}

static void sets_pad(u32 down)
{
	struct xi_set_piece p[16];
	int s = g_main_at, n;
	char line[64];

	sets_load();
	if (down & KEY_B) {
		page_leave();
		page_enter(MAIN_WORN);
		return;
	}
	if (s == SETS) {
		if (down & KEY_A) {
			xi_zone_lockstyle(&g_zone, NULL, 0);
			say_long("Your lockstyle is off.");
		}
		return;
	}
	if (down & KEY_Y) {
		for (int k = 0; k < 16; ++k) {
			const struct xi_worn *w = &g_zone.worn[k];

			g_sets[s][k] = w->slot && w->bag < XI_BAGS ?
					       g_zone.bag[w->bag][w->slot].id :
					       0;
		}
		sets_save();
		snprintf(line, sizeof(line), "Set %d keeps what you wear.",
			 s + 1);
		say_long(line);
		return;
	}
	if (!(down & (KEY_A | KEY_SELECT)) || !set_size(s))
		return;
	n = set_pieces(s, p);
	if (down & KEY_A) {
		xi_zone_equip_set(&g_zone, p, n);
		snprintf(line, sizeof(line), "You wear set %d.", s + 1);
	} else {
		xi_zone_lockstyle(&g_zone, p, n);
		snprintf(line, sizeof(line), "Your lockstyle is set %d.",
			 s + 1);
	}
	say_long(line);
	log_line("set %d: %d of %d pieces\n", s + 1, n, set_size(s));
}

/*
 * Our bazaar's page: the inventory's items, each with its price in the
 * bazaar. Opening it begins setting the prices, which shuts the bazaar
 * to buyers; A sets an item's price, Y takes it off, and B leaves,
 * which opens the bazaar again with the prices set.
 */
static int bazaar_rows(void)
{
	u8 slots[XI_BAG_SLOTS];

	return inventory(slots);
}

static void bazaar_row(int k, struct row *r)
{
	u8 slots[XI_BAG_SLOTS];
	const struct xi_item *it;

	if (k >= inventory(slots))
		return;
	it = &g_zone.bag[0][slots[k]];
	snprintf(r->left, sizeof(r->left), "%s", item_name(it->id));
	r->icon = it->id;
	if (it->price)
		snprintf(r->right, sizeof(r->right), "%lu gil",
			 (unsigned long)it->price);
	else
		r->colour = UI_GREY;
}

static void page_bazaar(void)
{
	page_list("Bazaar", "", bazaar_rows(), g_main_at, g_main_top,
		  bazaar_row, "Nothing to sell.",
		  "A: price  Y: take off  B: open the bazaar");
}

static void bazaar_pad(u32 down)
{
	u8 slots[XI_BAG_SLOTS];
	int n = inventory(slots), priced = 0;
	SwkbdState kb;
	char text[16] = "";

	if (down & KEY_B) {
		for (int k = 0; k < n; ++k)
			priced |= g_zone.bag[0][slots[k]].price != 0;
		xi_zone_bazaar_setting(&g_zone, 0);
		if (priced)
			say_long("Your bazaar is open.");
		page_leave();
		page_enter(MAIN_TOP);
		return;
	}
	if (g_main_at >= n || !(down & (KEY_A | KEY_Y)))
		return;
	if (down & KEY_Y) {
		xi_zone_bazaar_price(&g_zone, slots[g_main_at], 0);
		return;
	}
	swkbdInit(&kb, SWKBD_TYPE_NUMPAD, 2, 9);
	swkbdSetHintText(&kb, "price in gil");
	g_touch_held = 1;
	if (swkbdInputText(&kb, text, sizeof(text)) == SWKBD_BUTTON_CONFIRM &&
	    text[0])
		xi_zone_bazaar_price(&g_zone, slots[g_main_at],
				     (u32)strtoul(text, NULL, 10));
	log_line("bazaar price slot %u: %s\n", slots[g_main_at], text);
}

/*
 * a sale from our bazaar (0x10A), said as the game says it; the page
 * made again as the prices come back
 */
static void bazaar_sales(void)
{
	static u32 seen, bag;
	char line[96];

	if (g_zone.bag_changes != bag) {
		bag = g_zone.bag_changes;
		if (g_main == MAIN_BAZAAR)
			show_main();
	}
	if (g_zone.bazaar_sales == seen)
		return;
	seen = g_zone.bazaar_sales;
	snprintf(line, sizeof(line), "%s bought %s x%lu.", g_zone.sold_to,
		 item_name(g_zone.sold_item), (unsigned long)g_zone.sold_count);
	chat_line(0, line);
}

/*
 * The linkshell's message, to the log as the game puts it when it comes
 * (at zone-in, set, or asked for with /lsmes)
 */
static void ls_news(void)
{
	static u32 seen, denied;
	char line[200];

	if (g_zone.ls_denied != denied) {
		denied = g_zone.ls_denied;
		say_long("You cannot change the linkshell message.");
	}
	if (g_zone.ls_messages == seen)
		return;
	seen = g_zone.ls_messages;
	if (!g_zone.ls_message[0])
		return;
	snprintf(line, sizeof(line), "[Linkshell] %s%s%s%s", g_zone.ls_message,
		 g_zone.ls_poster[0] ? " (" : "", g_zone.ls_poster,
		 g_zone.ls_poster[0] ? ")" : "");
	chat_line(5, line);
}

/*
 * the delivery box's page made again as its slots come, and what was
 * done in it said
 */
static void dbox_news(void)
{
	static u32 seen, dones;
	const char *item = item_name(g_zone.dbox_item);
	int ok = g_zone.dbox_result == 1;
	char line[96];

	if (g_zone.dbox_changes != seen) {
		seen = g_zone.dbox_changes;
		if (g_mog == DBOX_LIST)
			show_mog();
	}
	if (g_zone.dbox_dones == dones)
		return;
	dones = g_zone.dbox_dones;
	switch (g_zone.dbox_done) {
	case XI_DBOX_TAKEN:
		if (ok)
			snprintf(line, sizeof(line), "Obtained: %s.", item);
		else
			snprintf(line, sizeof(line), "%s",
				 g_zone.dbox_result == 0xB9 ?
					 "Your inventory is full." :
					 "You could not take it.");
		break;
	case XI_DBOX_RETURNED:
		snprintf(line, sizeof(line),
			 ok ? "You return the %s to its sender." :
			      "You could not return it.",
			 item);
		break;
	case XI_DBOX_SENT:
		snprintf(line, sizeof(line),
			 ok ? "You send the %s." :
			 g_zone.dbox_result == 0xFE ?
			      "Their delivery box is full." :
			      "You could not send it.",
			 item);
		break;
	default:
		snprintf(line, sizeof(line),
			 ok ? "You call back the %s." :
			      "It could not be called back.",
			 item);
		break;
	}
	say_long(line);
}

/*
 * a player's check (0x0C9): its page opens, and is made again as more of
 * it comes
 */
static void inspects(void)
{
	static u32 seen;

	if (g_zone.inspects == seen)
		return;
	seen = g_zone.inspects;
	if (!g_ui || g_zone.inspect.id == g_login.character)
		return;
	if (g_mog != CHECK_GEAR) {
		g_menu = 0;
		mog_go(CHECK_GEAR, 0);
	} else {
		show_mog();
	}
}

/* the Moogle's menu, each time the server opens it (0x02E) */
static void mog_menu(void)
{
	static u32 seen;

	if (g_zone.mog_menus == seen)
		return;
	seen = g_zone.mog_menus;
	if (!g_ui)
		return;
	forget_said();
	g_menu = 0;
	g_bags = 0;
	mog_go(MOG_TOP, 0);
}

/* a row touched: the cursor's, and touched again, chosen as A */
static void bags_touch(int px, int py)
{
	int *at = g_bag_to ? &g_to_at : &g_bag_at;
	int k = page_row_at(px, py, g_bag_to ? g_nto : g_nbag,
			    g_bag_to ? g_to_top : g_bag_top);

	if (k < 0)
		return;
	if (k == *at) {
		bags_pad(KEY_A);
		return;
	}
	*at = k;
	show_bags();
}

static void menu_pad(u32 down)
{
	u8 top[DOS];
	int n = g_menu_list ? g_menu_n : menu_top(top);

	/* as main_pad: made again only for a button */
	if (!down)
		return;
	list_move(down, n, g_ui ? PAGE_ROWS : MENU_ROWS, &g_menu_at,
		  &g_menu_top);
	if (g_menu_list == DO_TRADE && trade_pad(down)) {
		show_menu();
		return;
	}
	/* where the cursor was: in the list, or in the kind it shows */
	if (g_magic_kind >= 0 &&
	    (g_menu_list == DO_MAGIC || g_menu_list == DO_ABILITY)) {
		g_kind_at[g_menu_list == DO_ABILITY][g_magic_kind] = g_menu_at;
		g_kind_top[g_menu_list == DO_ABILITY][g_magic_kind] =
			g_menu_top;
	} else if (g_menu_list) {
		g_list_at[g_menu_list] = g_menu_at;
		g_list_top[g_menu_list] = g_menu_top;
	}
	if (down & KEY_B) {
		if ((g_menu_list == DO_MAGIC || g_menu_list == DO_ABILITY) &&
		    g_magic_kind >= 0)
			magic_kind_enter(-1);
		else if (g_menu_list)
			g_menu_at = g_menu_top = g_menu_list = 0;
		else
			g_menu = 0;
	} else if (choosing_kind() && down & KEY_A) {
		if (g_menu_n)
			magic_kind_enter(g_menu_ids[g_menu_at]);
	} else if (g_menu_list && !choosing_kind() && down & (KEY_A | KEY_Y)) {
		if (g_menu_n)
			menu_use(!!(down & KEY_Y));
		g_menu = 0;
	} else if (down & KEY_A && g_menu_at < n) {
		int what = top[g_menu_at];

		g_menu_last = what;
		if (what == DO_HOME) {
			xi_zone_act(&g_zone, g_login.character,
				    g_zone.self_index, XI_HOME_POINT);
			g_menu = 0;
		} else if (what == DO_ATTACK || what == DO_DISENGAGE) {
			fight(what == DO_ATTACK);
			g_menu = 0;
		} else if (what == DO_RANGED) {
			shoot(g_target);
			g_menu = 0;
		} else if (what == DO_BAZAAR) {
			bazaar_open(g_target);
		} else if (what == DO_BLACKLIST) {
			xi_zone_blacklist(&g_zone, g_zone.entity[g_target].id,
					  name_of(g_zone.entity[g_target].id),
					  1);
			g_menu = 0;
		} else if (what == DO_DISMOUNT || what == DO_DIG) {
			/* the server says if a chocobo may dig here */
			xi_zone_act(&g_zone, g_login.character,
				    g_zone.self_index,
				    what == DO_DIG ? XI_DIG : XI_DISMOUNT);
			g_menu = 0;
		} else if (what == DO_MOUNT) {
			g_menu = 0;
			open_main();
			page_leave();
			page_enter(MAIN_MOUNTS);
			g_main_at = g_main_top = 0;
			show_main();
		} else if (what == DO_FISH) {
			fish_try_cast();
			g_menu = 0;
		} else if (what == DO_BAGS) {
			g_menu = 0;
			bags_open();
		} else if (what == DO_CHECK) {
			xi_zone_check(&g_zone, g_zone.entity[g_target].id,
				      (u16)g_target);
			g_menu = 0;
		} else if (what == DO_TALK) {
			talk_to(g_target);
			g_menu = 0;
		} else if (what == DO_TRUST) {
			list_enter(DO_MAGIC);
			magic_kind_enter(MAGIC_TRUST);
		} else if (what == DO_CHAT) {
			g_menu = 0;
			tell(g_target);
		} else if (what == DO_INVITE || what == DO_KICK ||
			   what == DO_LEADER || what == DO_ALLIANCE) {
			party_command(what, g_target);
			g_menu = 0;
		} else if (what == DO_TRADE && other_player(g_target)) {
			g_menu = 0;
			trade_ask(g_target);
		} else {
			list_enter(what);
		}
	}
	show_menu();
	show_health();
}

static void talk_to(int i)
{
	log_line("talk to %u: %s\n", i, name_of(g_zone.entity[i].id));
	xi_zone_act(&g_zone, g_zone.entity[i].id, (u16)i, XI_TALK);
	menus_talked();
}

/* a player asked to trade, as the game says it */
static void trade_ask(int i)
{
	char line[64];

	xi_zone_trade_ask(&g_zone, g_zone.entity[i].id, (u16)i);
	g_trade_with = g_zone.entity[i].id;
	snprintf(line, sizeof(line), "You offer to trade with %s.",
		 name_of(g_zone.entity[i].id));
	say_long(line);
}

/*
 * A trade's news from the server: asked of us (a prompt, A or B), opened
 * (our offer's list, empty), confirmed or taken back by the other,
 * cancelled, done
 */
static void trades(void)
{
	static u32 asks, steps, changes;
	char line[80];

	if (g_zone.trade_asks != asks) {
		asks = g_zone.trade_asks;
		g_trade_with = g_zone.trade_from;
		g_trade_prompt = 1;
		snprintf(line, sizeof(line), "%s wishes to trade with you.",
			 name_of(g_trade_with));
		say_long(line);
		show_menu();
	}
	if (g_zone.trade_changes != changes) {
		changes = g_zone.trade_changes;
		g_tab_dirty = 1;
	}
	if (g_zone.trade_steps == steps)
		return;
	steps = g_zone.trade_steps;
	switch (g_zone.trade_kind) {
	case XI_TRADE_OPEN:
		g_ptrade = 1;
		g_trade_prompt = 0;
		g_we_ok = g_they_ok = 0;
		g_menu = 1;
		list_enter(DO_TRADE);
		snprintf(line, sizeof(line), "Trading with %s.",
			 name_of(g_trade_with));
		say_long(line);
		show_menu();
		break;
	case XI_TRADE_CONFIRM:
		if (g_zone.trade_by != g_login.character) {
			g_they_ok = 1;
			snprintf(line, sizeof(line), "%s confirms the trade.",
				 name_of(g_trade_with));
			say_long(line);
		}
		show_menu();
		break;
	case XI_TRADE_UNCONFIRM:
		g_they_ok = 0;
		show_menu();
		break;
	case XI_TRADE_DONE:
		say_long("Trade complete.");
		trade_close();
		break;
	default:
		if (g_ptrade || g_trade_prompt)
			say_long("Trade cancelled.");
		g_trade_prompt = 0;
		trade_close();
		break;
	}
}

/* a party command on the player at entity i, and what it says */
static void party_command(int what, int i)
{
	const char *name = name_of(g_zone.entity[i].id);
	char line[64];

	if (what == DO_INVITE || what == DO_ALLIANCE) {
		xi_zone_invite(&g_zone, g_zone.entity[i].id, (u16)i,
			       what == DO_ALLIANCE);
		snprintf(line, sizeof(line), "You invite %s to your %s.", name,
			 what == DO_ALLIANCE ? "alliance" : "party");
	} else if (what == DO_KICK) {
		xi_zone_kick(&g_zone, name);
		snprintf(line, sizeof(line), "You remove %s from the party.",
			 name);
	} else {
		xi_zone_make_leader(&g_zone, name);
		snprintf(line, sizeof(line), "You make %s the party leader.",
			 name);
	}
	say_long(line);
}

/* our party's number in an alliance (0x0DD, 0x0C8): 0 out of one */
static int our_party(void)
{
	for (int i = 0; i < g_zone.nmembers; ++i)
		if (g_zone.member[i].id == g_login.character)
			return g_zone.member[i].party;
	return 0;
}

/* the alliance's other parties, on the Party page */
#define ALLIANCE_COLOUR 0xA8C8FFFFu

/*
 * The Party page: the game's party flag (Seek Party), and leaving, which
 * the game does with /pcmd leave. The treasure pool's items follow (A
 * lots, Y passes, as /lot and /pass), then in a party the members with
 * their jobs (0x0DD, 0x0DF).
 */
static int g_seeking;

/* the pool's slots that hold an item, in order */
static int pool_slots(u8 *slots)
{
	int n = 0;

	for (int i = 0; i < XI_POOL; ++i)
		if (g_zone.pool[i].item)
			slots[n++] = (u8)i;
	return n;
}

/* whether our party is in an alliance: a member in another party */
static int in_alliance(void)
{
	for (int i = 0; i < g_zone.nmembers; ++i)
		if (g_zone.member[i].party != our_party())
			return 1;
	return 0;
}

/* the Party page's Leave Alliance row: its leader may take it out */
static int leave_alliance_row(void)
{
	return in_alliance() && we_lead();
}

/*
 * what row k is: 0 Seek, 1 Leave, 2 a pool item, 3 a member, 4 Leave
 * Alliance; and which
 */
static int party_kind(int k, int *which)
{
	u8 slots[XI_POOL];
	int in_party = g_zone.nmembers > 1, npool = pool_slots(slots);

	*which = 0;
	if (k == 0)
		return 0;
	if (k == 1)
		return 5;
	if (in_party && k == 2)
		return 1;
	k -= 2 + in_party;
	if (leave_alliance_row() && k-- == 0)
		return 4;
	if (k < npool) {
		*which = slots[k];
		return 2;
	}
	*which = k - npool;
	return 3;
}

static void pf_ask_list(void)
{
	u8 m[XI_PF_ASK] = { 0 };

	m[4] = PF_REFRESH;
	xi_zone_pf(&g_zone, m);
	if (g_pf_state != PF_ON) {
		g_pf_state = PF_ASKED;
		g_pf_asked = osGetTime();
	}
}

/* the listings' page, the server asked for them again */
static void pf_open(void)
{
	g_pf_tries = 0;
	pf_ask_list();
	page_leave();
	page_enter(MAIN_PF);
}

static int pf_page(int page)
{
	return page == MAIN_PF || page == MAIN_PF_REG;
}

static int pf_shown(const struct pf_entry *e)
{
	return !g_pf_cat || e->cat == g_pf_cat;
}

/* the k-th listing of the category shown, or NULL */
static const struct pf_entry *pf_nth(int k)
{
	for (int i = 0; i < g_npf; ++i)
		if (pf_shown(&g_pf[i]) && k-- == 0)
			return &g_pf[i];
	return NULL;
}

enum { PFL_SHOW, PFL_LISTING, PFL_REFRESH, PFL_ROWS };
enum {
	PFR_KIND,
	PFR_CAT,
	PFR_ROLE,
	PFR_AUTO,
	PFR_MIN,
	PFR_COMMENT,
	PFR_GO,
	PFR_ROWS
};

static int pf_rows(void)
{
	int n = 0;

	if (g_main == MAIN_PF_REG)
		return PFR_ROWS;
	for (int i = 0; i < g_npf; ++i)
		n += pf_shown(&g_pf[i]);
	/* none: a row saying why */
	return PFL_ROWS + (n ? n : 1);
}

static void pf_row(int k, struct row *r)
{
	const struct pf_entry *e = pf_nth(k - PFL_ROWS);

	if (k == PFL_SHOW) {
		snprintf(r->left, sizeof(r->left), "Show");
		snprintf(r->right, sizeof(r->right), "< %s >",
			 g_pf_cats[g_pf_cat]);
	} else if (k == PFL_LISTING) {
		snprintf(r->left, sizeof(r->left), "%s",
			 g_pf_registered ? "Withdraw my listing" :
					   "Register...");
		r->colour = UI_GOLD;
	} else if (k == PFL_REFRESH) {
		snprintf(r->left, sizeof(r->left), "Refresh");
	} else if (!e) {
		snprintf(r->left, sizeof(r->left), "%s",
			 g_pf_state == PF_NONE ?
				 "This server has no Party Finder." :
			 g_pf_state == PF_ON ? "No one is listed." :
					       "Asking the server...");
		r->colour = UI_GREY;
	} else {
		snprintf(r->left, sizeof(r->left), "%s", e->name);
		if (e->kind == 2)
			snprintf(r->right, sizeof(r->right), "LFM %s%u %u/6",
				 job_name(e->job), e->level, e->size);
		else if (e->sub)
			snprintf(r->right, sizeof(r->right), "LFG %s%u/%s%u",
				 job_name(e->job), e->level, job_name(e->sub),
				 e->sub_level);
		else
			snprintf(r->right, sizeof(r->right), "LFG %s%u",
				 job_name(e->job), e->level);
		r->colour = e->kind == 2 ? UI_GOLD : UI_WHITE;
	}
}

static void pf_reg_row(int k, struct row *r)
{
	int lfm = g_pf_kind == 2;

	switch (k) {
	case PFR_KIND:
		snprintf(r->left, sizeof(r->left), "Looking for");
		snprintf(r->right, sizeof(r->right), "%s",
			 lfm ? "Members (LFM)" : "A group (LFG)");
		break;
	case PFR_CAT:
		snprintf(r->left, sizeof(r->left), "Category");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_pf_cats[g_pf_reg_cat]);
		break;
	case PFR_ROLE:
		snprintf(r->left, sizeof(r->left), "Role");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_pf_roles[g_pf_role]);
		break;
	case PFR_AUTO:
		snprintf(r->left, sizeof(r->left), "Accept requests at once");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_pf_auto ? "On" : "Off");
		r->colour = lfm ? UI_WHITE : UI_GREY;
		break;
	case PFR_MIN:
		snprintf(r->left, sizeof(r->left), "Lowest level");
		if (g_pf_min)
			snprintf(r->right, sizeof(r->right), "%d", g_pf_min);
		else
			snprintf(r->right, sizeof(r->right), "Any");
		r->colour = lfm && g_pf_auto ? UI_WHITE : UI_GREY;
		break;
	case PFR_COMMENT:
		snprintf(r->left, sizeof(r->left), "Comment");
		snprintf(r->right, sizeof(r->right), "%.31s",
			 g_pf_comment[0] ? g_pf_comment : "(A: type it)");
		break;
	default:
		snprintf(r->left, sizeof(r->left), "Register");
		r->colour = UI_GOLD;
		break;
	}
}

static void page_pf(void)
{
	const char *keys = "A: choose  B: back  X: close";

	if (g_main == MAIN_PF_REG) {
		page_list("Register", "Party Finder", PFR_ROWS, g_main_at,
			  g_main_top, pf_reg_row, "",
			  "Left/Right: change  A: choose  B: back");
		return;
	}
	if (g_main_at == PFL_SHOW)
		keys = "Left/Right: category  B: back";
	else if (pf_nth(g_main_at - PFL_ROWS))
		keys = pf_nth(g_main_at - PFL_ROWS)->kind == 2 ?
			       "A: ask to join  Y: comment  B: back" :
			       "A: invite  Y: comment  B: back";
	page_list("Party Finder", g_pf_registered ? "Listed" : "", pf_rows(),
		  g_main_at, g_main_top, pf_row, "", keys);
}

static void pf_register(void)
{
	u8 m[XI_PF_ASK] = { 0 };
	int fast = g_pf_kind == 2 && g_pf_auto;

	m[4] = PF_REGISTER;
	m[5] = (u8)g_pf_reg_cat;
	m[8] = (u8)g_pf_role;
	m[9] = (u8)g_pf_kind;
	m[10] = (u8)fast;
	m[11] = (u8)(fast ? g_pf_min : 0);
	memcpy(m + 12, g_pf_comment, strnlen(g_pf_comment, 60));
	xi_zone_pf(&g_zone, m);
}

/* A on a listing: ask to join a group, or invite a player */
static void pf_choose(const struct pf_entry *e)
{
	u8 m[XI_PF_ASK] = { 0 };
	char line[64];

	if (!strcasecmp(e->name, name_of(g_login.character))) {
		say_long("That is your own listing.");
		return;
	}
	if (e->kind == 2) {
		m[4] = PF_JOIN;
		m[5] = (u8)g_pf_role;
		memcpy(m + 8, e->name, strnlen(e->name, 16));
		xi_zone_pf(&g_zone, m);
		snprintf(g_pf_leader, sizeof(g_pf_leader), "%s", e->name);
		snprintf(line, sizeof(line), "You ask to join %s's party.",
			 e->name);
	} else {
		/* by its id: the server finds a player in another zone too */
		xi_zone_invite(&g_zone, e->id, 0, 0);
		snprintf(line, sizeof(line), "You invite %s to your party.",
			 e->name);
	}
	say_long(line);
}

static void pf_pad(u32 down)
{
	const struct pf_entry *e = pf_nth(g_main_at - PFL_ROWS);
	int step = down & KEY_DLEFT ? -1 : 1;

	if (down & KEY_B) {
		page_leave();
		page_enter(g_main == MAIN_PF_REG ? MAIN_PF : MAIN_PARTY);
		return;
	}
	if (g_main == MAIN_PF && down & (KEY_DLEFT | KEY_DRIGHT) &&
	    g_main_at == PFL_SHOW) {
		g_pf_cat = (g_pf_cat + step + 6) % 6;
	} else if (g_main == MAIN_PF && down & KEY_A) {
		if (g_main_at == PFL_LISTING && g_pf_registered) {
			u8 m[XI_PF_ASK] = { 0 };

			m[4] = PF_WITHDRAW;
			xi_zone_pf(&g_zone, m);
		} else if (g_main_at == PFL_LISTING) {
			page_leave();
			page_enter(MAIN_PF_REG);
		} else if (g_main_at == PFL_REFRESH) {
			g_pf_tries = 0;
			pf_ask_list();
		} else if (e) {
			pf_choose(e);
		}
	} else if (g_main == MAIN_PF && down & KEY_Y && e) {
		char line[120];

		snprintf(line, sizeof(line), "%s (%s): %s", e->name,
			 g_pf_roles[e->role < 5 ? e->role : 0],
			 e->comment[0] ? e->comment : "no comment");
		say_long(line);
	} else if (g_main == MAIN_PF_REG && down & (KEY_DLEFT | KEY_DRIGHT)) {
		if (g_main_at == PFR_KIND)
			g_pf_kind = 3 - g_pf_kind;
		else if (g_main_at == PFR_CAT)
			g_pf_reg_cat = (g_pf_reg_cat + step + 4) % 5 + 1;
		else if (g_main_at == PFR_ROLE)
			g_pf_role = (g_pf_role + step + 5) % 5;
		else if (g_main_at == PFR_AUTO)
			g_pf_auto = !g_pf_auto;
		else if (g_main_at == PFR_MIN)
			g_pf_min = (g_pf_min + 5 * step + 100) % 100;
	} else if (g_main == MAIN_PF_REG && down & KEY_A) {
		if (g_main_at == PFR_COMMENT) {
			type_text("A short comment", g_pf_comment,
				  sizeof(g_pf_comment));
		} else if (g_main_at == PFR_GO) {
			pf_register();
			page_leave();
			page_enter(MAIN_PF);
		}
	}
}

/* the page made again for new listings */
static void pf_redraw(void)
{
	if (g_main != MAIN_PF)
		return;
	list_move(0, pf_rows(), PAGE_ROWS, &g_main_at, &g_main_top);
	show_main();
}

static void pf_text(char *out, const u8 *in, size_t n)
{
	memcpy(out, in, n);
	out[n] = 0;
}

static void pf_listing(const u8 *p)
{
	struct pf_entry e;
	int k;

	memset(&e, 0, sizeof(e));
	e.cat = p[5];
	e.job = p[6];
	e.level = p[7];
	e.id = p[0x0C] | p[0x0D] << 8 | p[0x0E] << 16 | (u32)p[0x0F] << 24;
	pf_text(e.name, p + 0x10, 16);
	pf_text(e.comment, p + 0x20, 64);
	e.role = p[0x60];
	e.kind = p[0x61];
	e.size = p[0x62];
	e.sub = p[0x65];
	e.sub_level = p[0x66];
	/* a listing sent twice is kept once */
	for (k = 0; k < g_npf_new && g_pf_new[k].id != e.id; ++k)
		;
	if (k == PF_MOST)
		return;
	g_pf_new[k] = e;
	if (k == g_npf_new)
		++g_npf_new;
}

static void pf_read(const u8 *p)
{
	char line[100], who[17], why[49];

	switch (p[4]) {
	case PF_CLEAR:
		g_npf_new = 0;
		break;
	case PF_ENTRY:
		pf_listing(p);
		break;
	case PF_END:
		memcpy(g_pf, g_pf_new, sizeof(g_pf));
		g_npf = g_npf_new;
		g_npf_new = 0;
		g_pf_registered = 0;
		for (int k = 0; k < g_npf; ++k)
			if (!strcasecmp(g_pf[k].name,
					name_of(g_login.character)))
				g_pf_registered = 1;
		pf_redraw();
		break;
	case PF_REGISTERED:
	case PF_WITHDRAWN:
		g_pf_registered = p[4] == PF_REGISTERED;
		say_long(g_pf_registered ?
				 "You are listed in the Party Finder." :
				 "Your listing is withdrawn.");
		pf_ask_list();
		break;
	case PF_CHANGED:
		if (g_main == MAIN_PF)
			pf_ask_list();
		break;
	case PF_JOIN_ASKED:
		if (!p[8] || g_pf_asks == PF_ASKS)
			break;
		pf_text(g_pf_ask[g_pf_asks].name, p + 8, 16);
		g_pf_ask[g_pf_asks].job = p[5];
		g_pf_ask[g_pf_asks].level = p[6];
		g_pf_ask[g_pf_asks].role = p[7];
		++g_pf_asks;
		g_pf_prompt = 1;
		g_menu = 0;
		show_menu();
		break;
	case PF_JOIN_RESULT:
		pf_text(who, p + 8, 16);
		pf_text(why, p + 0x18, 48);
		if (p[5] == 1) {
			snprintf(line, sizeof(line), "%s accepts your request.",
				 who);
		} else {
			snprintf(line, sizeof(line), "%s declines: %s", who,
				 why[0] ? why : "no reason given");
			g_pf_leader[0] = 0;
		}
		say_long(line);
		break;
	default:
		break;
	}
}

/* the answer to the first join request: the server invites them */
static void pf_answer(int yes)
{
	u8 m[XI_PF_ASK] = { 0 };
	char line[64];

	m[4] = PF_RESPOND;
	m[5] = (u8)yes;
	memcpy(m + 8, g_pf_ask[0].name, strnlen(g_pf_ask[0].name, 16));
	xi_zone_pf(&g_zone, m);
	snprintf(line, sizeof(line), "You %s %s.", yes ? "accept" : "decline",
		 g_pf_ask[0].name);
	say_long(line);
	memmove(g_pf_ask, g_pf_ask + 1, sizeof(g_pf_ask) - sizeof(g_pf_ask[0]));
	--g_pf_asks;
	g_pf_prompt = g_pf_asks > 0;
}

/*
 * The server's Party Finder packets in turn. One not answered in
 * PF_WAIT_MS is asked again, PF_TRIES times, then the server has none.
 */
static void pf_news(void)
{
	static u32 seen;

	/* a new session counts from 0 */
	if (g_zone.npf < seen)
		seen = 0;
	if (g_zone.npf - seen > XI_PF_RING)
		seen = g_zone.npf - XI_PF_RING;
	while (seen != g_zone.npf) {
		g_pf_state = PF_ON;
		pf_read(g_zone.pf[seen++ % XI_PF_RING]);
	}
	if (g_pf_state == PF_ASKED && osGetTime() - g_pf_asked > PF_WAIT_MS) {
		if (++g_pf_tries < PF_TRIES) {
			pf_ask_list();
		} else {
			g_pf_state = PF_NONE;
			pf_redraw();
		}
	}
}

static int party_rows(void)
{
	u8 slots[XI_POOL];
	int in_party = g_zone.nmembers > 1;

	return 2 + in_party + leave_alliance_row() + pool_slots(slots) +
	       (in_party ? g_zone.nmembers : 0);
}

static void pool_row(int slot, struct row *r)
{
	const struct xi_trophy *t = &g_zone.pool[slot];

	if (t->count > 1)
		snprintf(r->left, sizeof(r->left), "%s x%lu",
			 item_name(t->item), (unsigned long)t->count);
	else
		snprintf(r->left, sizeof(r->left), "%s", item_name(t->item));
	r->icon = t->item;
	if (t->my_lot == XI_PASSED)
		snprintf(r->right, sizeof(r->right), "passed");
	else if (t->my_lot)
		snprintf(r->right, sizeof(r->right), "lot %u", t->my_lot);
	else if (t->best_lot && t->best_lot != XI_PASSED)
		snprintf(r->right, sizeof(r->right), "%.10s %u", t->best_name,
			 t->best_lot);
	if (t->my_lot)
		r->colour = UI_GREY;
}

static void party_row(int k, struct row *r)
{
	const struct xi_member *p;
	int which, kind = party_kind(k, &which);

	if (kind == 0) {
		snprintf(r->left, sizeof(r->left), "Seek Party");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_seeking ? "On" : "Off");
	} else if (kind == 5) {
		snprintf(r->left, sizeof(r->left), "Party Finder");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_pf_registered ? "Listed" : "");
	} else if (kind == 1) {
		snprintf(r->left, sizeof(r->left), "Leave Party");
	} else if (kind == 4) {
		snprintf(r->left, sizeof(r->left), "Leave Alliance");
	} else if (kind == 2) {
		pool_row(which, r);
	} else {
		p = &g_zone.member[which];
		snprintf(r->left, sizeof(r->left), "%s", p->name);
		if (p->level && p->sub_level)
			snprintf(r->right, sizeof(r->right), "%s%u/%s%u",
				 job_name(p->job), p->level,
				 job_name(p->sub_job), p->sub_level);
		else if (p->level)
			snprintf(r->right, sizeof(r->right), "%s%u",
				 job_name(p->job), p->level);
		r->colour = UI_GREY;
		if (p->leader)
			r->colour = UI_GOLD;
		/* the alliance's other parties: their number and HP */
		if (p->party != our_party()) {
			snprintf(r->right, sizeof(r->right), "party %d  %u%%",
				 p->party + 1, p->hpp);
			r->colour = ALLIANCE_COLOUR;
		}
	}
}

static void page_party(void)
{
	int which;

	page_list("Party", "", party_rows(), g_main_at, g_main_top, party_row,
		  "",
		  party_kind(g_main_at, &which) == 2 ?
			  "A: lot  Y: pass  B: back" :
			  "A: choose  B: back  X: close");
}

static void party_pad(u32 down)
{
	int which, kind = party_kind(g_main_at, &which);

	if (down & KEY_B) {
		page_leave();
		page_enter(MAIN_TOP);
	} else if (down & KEY_A && kind == 0) {
		g_seeking = !g_seeking;
		xi_zone_seek_party(&g_zone, g_seeking);
		say_long(g_seeking ? "You are seeking a party." :
				     "You are no longer seeking a party.");
	} else if (down & KEY_A && kind == 5) {
		pf_open();
	} else if (down & KEY_A && (kind == 1 || kind == 4)) {
		xi_zone_leave_party(&g_zone, kind == 4);
		say_long(kind == 4 ? "Your party leaves the alliance." :
				     "You leave the party.");
		shut_main();
	} else if (down & (KEY_A | KEY_Y) && kind == 2 &&
		   !g_zone.pool[which].my_lot) {
		if (down & KEY_A)
			xi_zone_lot(&g_zone, (u8)which);
		else
			xi_zone_pass(&g_zone, (u8)which);
		log_line("%s pool slot %d\n", down & KEY_A ? "lot" : "pass",
			 which);
	}
}

/* the Party page made again as the treasure pool changes (0x0D2, 0x0D3) */
static void pool_news(void)
{
	static u32 seen;

	if (g_zone.pool_changes == seen)
		return;
	seen = g_zone.pool_changes;
	if (g_main == MAIN_PARTY) {
		list_move(0, party_rows(), PAGE_ROWS, &g_main_at, &g_main_top);
		show_main();
	}
}

/*
 * a Raise or a Tractor offered while we are dead (0x0F9): a prompt, A
 * accepts and B declines. Getting up ends it.
 */
static void res_offers(void)
{
	static u32 seen;

	if (g_res_prompt && !we_are_dead()) {
		g_res_prompt = 0;
		show_menu();
	}
	if (g_zone.res_offers == seen)
		return;
	seen = g_zone.res_offers;
	if (!we_are_dead() || (g_zone.res_type != 1 && g_zone.res_type != 2))
		return;
	g_res_prompt = g_zone.res_type;
	g_menu = 0;
	say_long(g_res_prompt == 1 ? "You are offered a Raise." :
				     "You are offered a Tractor.");
	show_menu();
}

/*
 * Fishing (LandSandBoat's fishingutils, XiPackets 0x0110 and 0x0115).
 * /fish casts (0x01A 0x0E) and our status goes to 56 (50 for the old
 * game). The PC client waits HOOK_MS, then asks whether anything bit
 * (0x110 mode 2): the server sends the fish (0x115) and the fight is
 * fish.c's, D-pad left and right to meet its arrows, A to reel in and B
 * to let go. The outcome is a status of 58 to 62 (39 to 43); its motion
 * played, we ask to be let go (mode 4).
 */
#define HOOK_MS 13000 /* LandSandBoat's longest wait for a bite */
#define RELEASE_MS 4000
#define FISH_W 200

static int fish_cast(int status)
{
	return status == 56 || status == 50;
}

static int fish_outcome(int status)
{
	return (status >= 58 && status <= 62) || (status >= 39 && status <= 43);
}

static int fish_fighting(void)
{
	struct fish_view v;

	fish_state(&v);
	return v.on;
}

/*
 * A cast, where the client allows one (FFXiMain 0x10180090): a point
 * FISH_AHEAD before us and FISH_UP over our feet, which nothing stands
 * between us and, over water (collide.h's COL_WATER) no more than
 * FISH_BELOW down. Collision from before the surfaces' kinds were kept
 * lets any cast go.
 */
#define FISH_AHEAD 4.0f
#define FISH_UP 1.0f
#define FISH_BELOW 100.0f
static void fish_try_cast(void)
{
	float from[3] = { g_me[0], g_me[1] + FISH_UP * g_up, g_me[2] };
	float at[3] = { g_me[0] + FISH_AHEAD * cosf(g_me_yaw), from[1],
			g_me[2] - FISH_AHEAD * sinf(g_me_yaw) };
	float below[3] = { at[0], at[1] - FISH_BELOW * g_up, at[2] };
	int kind = col_surface(at[0], at[1], at[2]);

	if (kind != -2 && (kind != COL_WATER || col_ray(from, at, 0) < 1.0f ||
			   col_ray(at, below, 0) >= 1.0f)) {
		say_long("You cannot fish here.");
		log_line("fishing: no water ahead (%d)\n", kind);
		return;
	}
	xi_zone_act(&g_zone, g_login.character, g_zone.self_index, XI_FISH);
	log_line("fishing: cast\n");
}

static void fish_game(void)
{
	static int was, asked, release;
	static u32 bites;
	static u64 cast_at, done_at;
	int st = g_zone.status;
	u64 now = osGetTime();
	int32_t para, para2;
	int ask;

	if (fish_cast(st) && !fish_cast(was)) {
		cast_at = now;
		asked = 0;
	}
	if (fish_cast(st) && !asked && now - cast_at >= HOOK_MS) {
		xi_zone_fishing(&g_zone, 2, 0, 0);
		asked = 1;
		log_line("fishing: anything biting?\n");
	}
	if (g_zone.bites != bites) {
		struct fish_params p = {
			g_zone.fish[0], g_zone.fish[1],	   g_zone.fish[2],
			g_zone.fish[3], g_zone.fish[4],	   g_zone.fish[5],
			g_zone.fish[6], g_zone.fish_sense, g_zone.fish_intuition
		};

		bites = g_zone.bites;
		fish_start(&p, (u32)now);
		g_menu = 0;
		log_line("fishing: a fish, stamina %u, %u s\n", p.stamina,
			 p.time);
	}
	if (fish_fighting()) {
		u32 down = keys_down();

		ask = fish_step(!!(down & KEY_DLEFT), !!(down & KEY_DRIGHT),
				!!(down & KEY_A), !!(down & KEY_B), &para,
				&para2);
		if (ask == FISH_END) {
			xi_zone_fishing(&g_zone, 3, para, para2);
			log_line("fishing: the end, %ld\n", (long)para);
		} else if (ask == FISH_WARN) {
			xi_zone_fishing(&g_zone, 5, para, 0);
		}
	}
	if (fish_outcome(st) && !fish_outcome(was)) {
		fish_stop();
		done_at = now;
		release = 1;
	}
	if (release && now - done_at >= RELEASE_MS) {
		xi_zone_fishing(&g_zone, 4, 0, 0);
		release = 0;
		log_line("fishing: let go\n");
	}
	was = st;
}

/*
 * The fight on the top screen: the fish's stamina, the time left, the
 * arrow to press (gold for a golden one), and when to reel in
 */
static void fish_draw(void)
{
	struct fish_view v;
	float x = (UI_TOP_W - FISH_W) / 2, y = 52;
	char s[24];

	fish_state(&v);
	if (!v.on)
		return;
	hud_box(x, y, FISH_W, 44, v.reel);
	ui_print_small(x + 6, y + 4, "Fish", UI_WHITE);
	snprintf(s, sizeof(s), "%d s", v.seconds);
	ui_print_small(x + FISH_W - 6 - ui_small_width(s), y + 4, s,
		       v.seconds <= 10 ? HURT_COLOUR : UI_WHITE);
	gauge(x + 6, y + 18, FISH_W - 12, 4, v.percent, 100, HP_COLOUR);
	if (v.arrow != FISH_NO_ARROW) {
		const char *a = v.arrow == FISH_LEFT ? "<<<" : ">>>";

		ui_print(x + (FISH_W - ui_print_width(a)) / 2, y + 24, a,
			 v.golden ? UI_GOLD : UI_WHITE);
	} else if (v.reel) {
		ui_print_small(x + (FISH_W - ui_small_width("A: reel in")) / 2,
			       y + 26, "A: reel in", UI_GOLD);
	}
}

/* an invite come: a prompt, A joins and B declines */
static void invites(void)
{
	static u32 seen;
	char line[64];

	if (g_zone.invites == seen)
		return;
	seen = g_zone.invites;
	if (g_pf_leader[0] && !strcasecmp(g_zone.invite_name, g_pf_leader)) {
		g_pf_leader[0] = 0;
		xi_zone_invite_answer(&g_zone, 1);
		snprintf(line, sizeof(line), "You join %s's party.",
			 g_zone.invite_name);
		say_long(line);
		return;
	}
	g_invite_prompt = 1;
	snprintf(line, sizeof(line), "%s asks you to join a party.",
		 g_zone.invite_name);
	say_long(line);
	show_menu();
}

/* the main menu's Trade: an NPC's trade window, a player asked, or no one */
static void main_trade(void)
{
	if (npc(g_target)) {
		g_menu = 1;
		list_enter(DO_TRADE);
		show_menu();
	} else if (other_player(g_target)) {
		trade_ask(g_target);
	} else {
		say_long("Select target to trade with.");
	}
}

/* the command menu at once at the spells or the job abilities we know */
static void open_list(int magic)
{
	g_menu = 1;
	list_enter(magic ? DO_MAGIC : DO_ABILITY);
	show_menu();
}

/* the tabs' names on the last row, the one showing lit, a rule above */
#define TAB_WIDTH 6
static void show_tabs(void)
{
	static const char *const name[TABS] = { "Main",	 "Map", "Chat",
						"Party", "LS",	"Config" };

	printf("\x1b[28;0H----------------------------------------");
	printf("\x1b[29;0H");
	for (int t = 0; t < TABS; ++t)
		printf("%s%-*s\x1b[0m", t == g_tab ? "\x1b[33;1m" : "",
		       TAB_WIDTH, name[t]);
}

/*
 * The Main, Chat, Party and LS tabs as pages of ours (ui.pak): the Main
 * tab's two lines of how we are over its log, the others' log under
 * their names, each log in a window with its newest lines at the foot,
 * wrapped to its width, and the tabs' names along the foot of the
 * screen, touched to change tab. The Debug tab stays text, the map its
 * own.
 */
#define TABS_Y 216
/*
 * the tabs along the foot (tabslots.h): Main, then the slots, each a
 * Main Menu button (CMD_*) or the Chat tab, which holds the party's and
 * the linkshells' lines too
 */
#define ROW_TABS TAB_SLOTS
#define TAB_BUTTON_W (UI_W / ROW_TABS)
/* what a slot holds, short enough for its button; Main's is -1 */
static const char *const g_tab_label[CMDS] = {
	"Status", "Equip", "Items",  "Magic",  "Abils",	 "Hotbar", "Party",
	"LS",	  "Map",   "Quests", "Missn",  "KeyItm", "Region", "Time",
	"Synth",  "Emote", "Trade",  "Config", "Scan",	 "Bazaar", "Photo",
	"XIFO",	  "Squad", "Camp",   "Help",   "Co-op",
};

/* what the slot whose button is at px holds */
static int tab_at(int px)
{
	int k = px / TAB_BUTTON_W;

	return tabslot(k < ROW_TABS ? k : ROW_TABS - 1);
}

static const char *tab_label(int slot)
{
	int what = tabslot(slot);

	return slot == 0	 ? "Main" :
	       what == SLOT_CHAT ? "Chat" :
	       what >= 0 && what < CMDS && g_tab_label[what] ?
				   g_tab_label[what] :
				   "?";
}
#define LOG_ROW_H 17
#define LOG_ROWS_MAX 16
#define WRAP_ROWS 8

static int tab_page(int tab)
{
	return tab == TAB_MAIN || (tab >= TAB_CHAT && tab <= TAB_LS);
}

/*
 * The rows a line takes w pixels wide, broken at a space where one
 * fits: where each starts and how long it is
 */
static int wrap(const char *s, float w, int *start, int *len, int max)
{
	int n = 0, at = 0;

	while (s[at] && n < max) {
		float x = 0.0f;
		int k = 0, space = -1;

		while (s[at + k] && x + ui_char_width(s[at + k]) <= w) {
			if (s[at + k] == ' ')
				space = k;
			x += ui_char_width(s[at + k++]);
		}
		if (s[at + k] && space > 0)
			k = space;
		if (!k)
			k = 1;
		start[n] = at;
		len[n++] = k;
		at += k;
		while (s[at] == ' ')
			++at;
	}
	return n;
}

/* a log's newest lines, wrapped, filling rows from the foot up */
/*
 * A log line's icon, LOG_ICON square at x, y: a spell's element, an
 * item's, a status effect's, or a badge of two letters on a colour
 */
#define LOG_ICON 14
static void status_icon(u16 status, float x, float y, float size);
static const struct {
	char text[3];
	u32 colour;
} g_badge[] = {
	{ "", 0 },
	{ "At", 0x8C5A28FFu },
	{ "Mi", 0x505A6EFFu },
	{ "Cr", 0xB48C28FFu },
	{ "JA", 0xB4783CFFu },
	{ "WS", 0xB43C3CFFu },
	{ "KO", 0x6E2828FFu },
	{ "XP", 0x3C8C64FFu },
	{ "Sk", 0x3C64B4FFu },
	{ "RA", 0x8C6E28FFu },
};

static void log_icon(const struct log_mark *m, float x, float y)
{
	static const char *const element[8] = {
		"elfire",   "elice",   "elwind", "elearth",
		"elthunde", "elwater", "elholy", "eldark",
	};

	if (m->icon == LOG_ELEMENT && m->id < 8) {
		ui_image(x, y, x + LOG_ICON, y + LOG_ICON, element[m->id], 0, 0,
			 16, 16);
	} else if (m->icon == LOG_ITEM) {
		item_icon(m->id, x - 1, y - 1);
	} else if (m->icon == LOG_STATUS) {
		status_icon(m->id, x, y, LOG_ICON);
	} else if (m->icon == LOG_BADGE && m->id < ARRAY_SIZE(g_badge)) {
		ui_fill(x, y, x + LOG_ICON, y + LOG_ICON,
			g_badge[m->id].colour);
		ui_print_small(
			x + (LOG_ICON - ui_small_width(g_badge[m->id].text)) /
					2,
			y, g_badge[m->id].text, UI_WHITE);
	}
}

static void draw_log(int which, float x, float y, float w, int rows)
{
	struct {
		u32 line;
		int start, len;
	} row[LOG_ROWS_MAX];
	static char shown[HIST][180];
	int nrow = 0;

	for (u32 back = 0; back < HIST && back < g_nhist[which] &&
			   nrow < rows && nrow < LOG_ROWS_MAX;
	     ++back) {
		u32 k = (g_nhist[which] - 1 - back) % HIST;
		int start[WRAP_ROWS], len[WRAP_ROWS], n;
		float iw = g_hist[which][k].mark.icon ? LOG_ICON + 3 : 0;

		snprintf(shown[k], sizeof(shown[k]),
			 g_hist[which][k].count > 1 ? "%s  x%u" : "%s",
			 g_hist[which][k].text, g_hist[which][k].count);
		n = wrap(shown[k], w - iw, start, len, WRAP_ROWS);
		for (int i = n - 1; i >= 0 && nrow < rows; --i) {
			row[nrow].line = k;
			row[nrow].start = start[i];
			row[nrow++].len = len[i];
		}
	}
	for (int r = 0; r < nrow; ++r) {
		const struct log_mark *m = &g_hist[which][row[r].line].mark;
		float ry = y + (rows - 1 - r) * LOG_ROW_H;
		float iw = m->icon ? LOG_ICON + 3 : 0;
		char text[180];

		if (m->icon && !row[r].start)
			log_icon(m, x, ry + 1);
		snprintf(text, sizeof(text), "%.*s", row[r].len,
			 shown[row[r].line] + row[r].start);
		ui_print(x + iw, ry, text, g_hist[which][row[r].line].colour);
	}
}

/* the Main tab's two lines: what is targeted, then our HP, MP and TP */
/* the Main tab's top rows without a party (strip.h) */
static void health_strip(float h)
{
	const struct xi_entity *t = g_target >= 0 ? &g_zone.entity[g_target] :
						    NULL;
	struct strip s = {
		.hp = our_hp(),
		.hp_max = g_zone.stats.hp_max,
		.mp = (long)g_zone.mp,
		.mp_max = g_zone.stats.mp_max,
		.tp = (long)g_zone.tp,
		.dead = we_are_dead(),
		.target = t ? shown_name(t) : NULL,
		.target_hpp = t ? t->hpp : 0,
		.engaged = g_engaged,
		.away = t ? distance_to(g_target) : 0.0f,
		.zone = map_zone_name(g_zone.zone),
		.vana_seconds = vana_now(),
	};

	strip_draw(&s, h);
}

/*
 * The party on the Main tab, in place of its two lines, for a support job
 * to target from: us and each member, three cards a row, each its name,
 * HP and its HP and MP bars, the target's lit. A touch targets one, and
 * touched again opens the menu, as A does. Members in other zones are
 * dimmed.
 */
#define CARD_W 104
#define CARD_H 20
#define CARDS 6
#define CARD_SHADE 0x10182890u
#define CARDS_H 44

struct card {
	const char *name;
	long hp;
	int hpp, mpp, index; /* index: the entity, -1 not here */
};

/* a party or alliance member's entity, or -1 when not in sight */
static int member_at(const struct xi_member *p)
{
	int at = p->index < XI_ENTITIES && p->zone == g_zone.zone &&
				 g_zone.entity[p->index].seen &&
				 g_zone.entity[p->index].id == p->id ?
			 p->index :
			 -1;

	/* a trust's 0x0DD may not give its index or zone: by its id */
	for (int k = 0; at < 0 && k < XI_ENTITIES; ++k)
		if (g_zone.entity[k].seen && g_zone.entity[k].id == p->id)
			at = k;
	return at;
}

/*
 * the cards: us, then our party's members; the alliance's others are on
 * the top screen (alliance_cards()) and the Party page
 */
static int party_cards(struct card *c)
{
	const struct xi_stats *st = &g_zone.stats;
	int n = 0;

	if (g_zone.self_index < XI_ENTITIES) {
		c[n].name = g_zone.entity[g_zone.self_index].name;
		c[n].hp = our_hp();
		c[n].hpp = st->hp_max ? (int)(100 * our_hp() / st->hp_max) : 0;
		c[n].mpp = st->mp_max ? (int)(100 * g_zone.mp / st->mp_max) : 0;
		c[n++].index = g_zone.self_index;
	}
	for (int i = 0; i < g_zone.nmembers && n < CARDS; ++i) {
		const struct xi_member *p = &g_zone.member[i];
		int at = member_at(p);

		if (p->id == g_login.character || p->party != our_party())
			continue;
		c[n].name = p->name;
		c[n].hp = (long)p->hp;
		c[n].hpp = p->hpp;
		c[n].mpp = p->mpp;
		c[n++].index = at;
	}
	return n > 1 ? n : 0;
}

static void draw_cards(const struct card *c, int n)
{
	for (int k = 0; k < n; ++k) {
		float x = 4 + k % 3 * CARD_W, y = 2 + k / 3 * (CARD_H + 1);
		int lit = c[k].index >= 0 && c[k].index == g_target;
		u32 ink = c[k].index < 0 ? UI_GREY :
			  k == 0	 ? UI_WHITE :
					   0x8CBEFFFFu;
		char name[20], hp[12];
		float w;

		ui_fill(x + 1, y, x + CARD_W - 1, y + CARD_H,
			lit ? LIT : CARD_SHADE);
		ui_fill(x + 1, y, x + CARD_W - 1, y + 1, 0xFFFFFF40u);
		snprintf(hp, sizeof(hp), "%ld", c[k].hp);
		w = ui_small_width(hp);
		ui_print_small(x + CARD_W - 5 - w, y + 1, hp,
			       c[k].hpp < 25 ? 0xFF8C3CFFu :
			       c[k].hpp < 50 ? 0xFFE650FFu :
					       UI_WHITE);
		snprintf(name, sizeof(name), "%s", c[k].name);
		fit_small(name, sizeof(name), CARD_W - 14 - w);
		ui_print_small(x + 4, y + 1, name, lit ? UI_GOLD : ink);
		gauge(x + 4, y + 15, 64, 3, c[k].hpp, 100, HP_COLOUR);
		gauge(x + 72, y + 15, CARD_W - 77, 3, c[k].mpp, 100, MP_COLOUR);
	}
}

/* a touch of the party's cards: 1 if it was one */
static int party_touch(int px, int py)
{
	struct card c[CARDS];
	int n = party_cards(c), k;

	if (!tab_page(g_tab) || !n || py >= CARDS_H || px < 4)
		return 0;
	k = (px - 4) / CARD_W + (py - 2) / (CARD_H + 1) * 3;
	if (k < 0 || k >= n || c[k].index < 0)
		return 1;
	if (c[k].index == g_target) {
		open_menu();
		show_menu();
		return 1;
	}
	g_target = c[k].index;
	g_tab_dirty = 1;
	show_health();
	return 1;
}

/* what the cards show, to make the page again when it changes */
static u32 cards_seen(void)
{
	struct card c[CARDS];
	int n = party_cards(c);
	u32 h = (u32)n * 31u + (u32)g_target;

	for (int k = 0; k < n; ++k)
		h = h * 131u + (u32)c[k].hp * 7u + (u32)c[k].mpp +
		    (u32)c[k].index;
	return h;
}

/* the flick keys' left edge: the log's right third */
#define KB_X (UI_W * 2 / 3)

/* what the keyboard has typed, after where it goes, its end in w */
/*
 * The line being typed, where it goes before it: touched there (or L),
 * it goes to the next kind (chat_mode_next). Where it was drawn, for the
 * touch.
 */
static float g_typed_x, g_typed_y, g_typed_w;

static void typed_line(float x, float y, float w)
{
	char line[160];
	const char *from = line;

	g_typed_x = x;
	g_typed_y = y;
	g_typed_w = w;
	snprintf(line, sizeof(line), "<%s> %s_", say_name(say_kind()),
		 kb_text());
	while (*from && ui_print_width(from) > w)
		++from;
	ui_print(x, y, from, chat_colour((u8)say_kind()));
}

/*
 * A row over Main's log (stick_buttons): L3 at its left, R3 at its
 * right but while the flick keys cover it, and between them Bar (the
 * crossbar always shown, or only with ZL or ZR held), then, while
 * something is pinned, Pin (the pins on the top screen shown or hidden)
 * and Guide (the first pin's walkthrough)
 */
#define STICK_W 52
#define STICK_H 16
#define PIN_BUTTON_X (UI_W / 2 - STICK_W - 3)
#define GUIDE_BUTTON_X (UI_W / 2 + 3)
#define BAR_W 40
#define BAR_BUTTON_X (PIN_BUTTON_X - 3 - BAR_W)

/* R3's button, but where the flick keys cover it */
static int r3_shown(void)
{
	return !kb_is_open() || kb_is_full();
}

static int stick_at(int px, int py)
{
	if (g_tab != TAB_MAIN || py < CARDS_H || py >= CARDS_H + STICK_H + 4)
		return 0;
	if (px >= BAR_BUTTON_X && px < BAR_BUTTON_X + BAR_W)
		return 7;
	if (g_chr_npins && px >= PIN_BUTTON_X && px < PIN_BUTTON_X + STICK_W)
		return 5;
	if (g_chr_npins && px >= GUIDE_BUTTON_X &&
	    px < GUIDE_BUTTON_X + STICK_W)
		return 6;
	if (px >= UI_W - 6 - STICK_W)
		return r3_shown() ? 4 : 0;
	return px < 6 + STICK_W ? 3 : 0;
}

static void stick_button_w(float x, float w, const char *label, int lit)
{
	ui_fill(x, CARDS_H + 2, x + w, CARDS_H + 2 + STICK_H,
		lit ? 0x806020D0u : 0x00000090u);
	ui_print_small(x + (w - ui_small_width(label)) / 2, CARDS_H + 3, label,
		       lit ? UI_GOLD : UI_WHITE);
}

static void stick_button(float x, const char *label, int lit)
{
	stick_button_w(x, STICK_W, label, lit);
}

static void stick_buttons(void)
{
	stick_button(6, g_target >= 0 ? "L3 Lock" : "L3 Heal", g_lock);
	stick_button_w(BAR_BUTTON_X, BAR_W, "Bar", g_xb_shown);
	if (r3_shown())
		stick_button(UI_W - 6 - STICK_W, "R3 View", g_first);
	if (g_chr_npins) {
		stick_button(PIN_BUTTON_X, "Pin", !g_chr_pins_off);
		stick_button(GUIDE_BUTTON_X, "Guide", 0);
	}
}

/*
 * The Chat tab's button at its log's top right (g_log_top): where R's
 * line goes, the next kind for each touch. A tell asks whom.
 */
#define MODE_W 84
static float g_log_top;
/* where the log's lines start: a touch below opens the keyboard */
static float g_log_y = UI_H;

static int chat_mode_at(int px, int py)
{
	return g_tab == TAB_CHAT && px >= UI_W - 6 - MODE_W &&
	       py >= g_log_top && py < g_log_top + STICK_H + 4;
}

static void chat_mode_button(void)
{
	char label[32];
	int kind = say_kind();

	snprintf(label, sizeof(label), "To: %.14s", say_name(kind));
	ui_fill(UI_W - 6 - MODE_W, g_log_top + 2, UI_W - 6,
		g_log_top + 2 + STICK_H, 0x00000090u);
	ui_print_small(UI_W - 6 - MODE_W + 4, g_log_top + 3, label,
		       chat_colour((u8)kind));
}

static void chat_mode_next(void)
{
	/* a tell begun from the target menu gives way to the kind chosen */
	g_tell_to[0] = 0;
	g_chat_mode = (g_chat_mode + 1) % CHAT_MODES;
	if (g_chat_modes[g_chat_mode] == 3) {
		SwkbdState kb;
		char name[16];

		swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, sizeof(name) - 1);
		swkbdSetHintText(&kb, "Tell whom?");
		swkbdSetInitialText(&kb, g_tell_name);
		g_touch_held = 1;
		if (swkbdInputText(&kb, name, sizeof(name)) ==
			    SWKBD_BUTTON_CONFIRM &&
		    name[0])
			snprintf(g_tell_name, sizeof(g_tell_name), "%s", name);
		else
			g_chat_mode = 0;
	}
	g_tab_dirty = 1;
}

/* the first pin's walkthrough, its next step near the top */
static void pin_guide(void)
{
	int most;

	if (!chr_ready() || !chr_go(g_chr_pin[0]))
		return;
	g_chr_nhist = 0;
	g_chr_back = MAIN_CHR_HOME;
	most = g_chr_nlines > CHR_SEEN ? g_chr_nlines - CHR_SEEN : 0;
	for (int k = 0; k < g_chr_nlines; ++k)
		if (g_chr_line[k].mark == STEP_NEXT) {
			g_chr_top = k > 2 ? k - 2 : 0;
			break;
		}
	if (g_chr_top > most)
		g_chr_top = most;
	g_menu = 0;
	show_main();
}

static void stick_press(int which)
{
	const struct xi_entity *self =
		g_zone.self_index < XI_ENTITIES ?
			&g_zone.entity[g_zone.self_index] :
			NULL;

	if (which == 6) {
		pin_guide();
		return;
	}
	if (which == 7) {
		g_xb_shown = !g_xb_shown;
		config_save();
	} else if (which == 5) {
		g_chr_pins_off = !g_chr_pins_off;
	} else if (which == 4) {
		g_first = !g_first;
	} else if (g_target >= 0) {
		g_lock = !g_lock;
		say_long(g_lock ? "Target locked." : "Lock released.");
	} else if (self && self->status == RESTING) {
		xi_zone_stand(&g_zone);
	} else {
		xi_zone_rest(&g_zone);
	}
	g_tab_dirty = 1;
}

static void show_tab_page(void)
{
	static const char *const title[] = { "Chat", "Party", "Linkshell" };
	struct card cards[CARDS];
	int ncards, rows, which;
	float top, log_y;

	g_tab_dirty = 0;
	ui_screen(UI_BOTTOM);
	ui_clear();
	ui_fill(0, 0, UI_W, UI_H, BACKDROP);
	/* the party stays over every tab's page, in place of its title */
	ncards = party_cards(cards);
	if (ncards) {
		draw_cards(cards, ncards);
		top = CARDS_H;
	} else if (g_tab == TAB_MAIN) {
		health_strip(CARDS_H);
		top = CARDS_H;
	} else {
		ui_print(10, 6, title[g_tab - TAB_CHAT], UI_GOLD);
		top = 26;
	}
	ui_frame(4, top, UI_W - 8, TABS_Y - 2 - top, 1.0f, 0);
	/*
	 * Main's log starts under its row of L3, Pin, Guide and R3, and
	 * the pins' lines under that, while the keyboard is shut
	 */
	log_y = top + 5 + (g_tab == TAB_MAIN ? STICK_H + 2 : 0);
	g_pin_to_y = -1.0f;
	if (g_tab == TAB_MAIN && !kb_is_open() && g_npin_rows) {
		float h = g_npin_rows * PIN_ROW_H + 2 * PIN_FRAME_IN;

		ui_frame(PIN_FRAME_X, log_y, UI_W - 2 * PIN_FRAME_X, h, 1.0f,
			 0);
		for (int r = 0; r < g_npin_rows; ++r) {
			float x = PIN_FRAME_X + PIN_FRAME_IN;
			float ry = log_y + PIN_FRAME_IN + r * PIN_ROW_H;

			if (g_pin_colour[r] != PIN_TO_ROW) {
				ui_print_small(x, ry, g_pin_row[r],
					       g_pin_colour[r]);
				continue;
			}
			g_pin_to_y = ry;
			x += ui_print_small(x, ry, "To: ", UI_GOLD);
			x += ui_print_small(x, ry, "Quest",
					    way_to_found() ? UI_GREY :
							     UI_WHITE);
			x += ui_print_small(x, ry, "  |  ", UI_GREY);
			ui_print_small(x, ry, g_pin_row[r],
				       way_to_found() ? UI_WHITE : UI_GREY);
			ui_print_small(UI_W - PIN_FRAME_X - PIN_FRAME_IN - 8,
				       ry, "x", UI_GOLD);
		}
		log_y += h + 3;
	}
	rows = (int)((TABS_Y - 7 - log_y) / LOG_ROW_H);
	g_log_y = log_y;
	which = g_tab == TAB_MAIN ? 0 : 1 + g_tab - TAB_CHAT;
	if (kb_is_open() && kb_is_full()) {
		/* QWERTY across the log, what is typed over it */
		typed_line(12, log_y, UI_W - 24);
		kb_draw(8, log_y + LOG_ROW_H + 2, UI_W - 16,
			TABS_Y - 8 - (log_y + LOG_ROW_H + 2));
	} else if (kb_is_open()) {
		/* flick keys at the log's right, for the right thumb */
		draw_log(which, 12, log_y, KB_X - 16, rows - 1);
		typed_line(12, log_y + (rows - 1) * LOG_ROW_H, KB_X - 16);
		kb_draw(KB_X, top + 4, UI_W - 8 - KB_X, TABS_Y - 6 - top - 4);
	} else {
		draw_log(which, 12, log_y, UI_W - 24, rows);
	}
	if (g_tab == TAB_MAIN)
		stick_buttons();
	g_log_top = top;
	if (g_tab == TAB_CHAT)
		chat_mode_button();
	draw_tab_row();
	ui_show(1);
}

/* the tabs' names along the foot, the one showing lit (Config's, open) */
static void draw_tab_row(void)
{
	for (int i = 0; i < ROW_TABS; ++i) {
		int t = tabslot(i);
		float x = i * TAB_BUTTON_W;
		int on = g_config_tab	? t == CMD_CONFIG :
			 g_emote_tab	? t == CMD_EMOTES :
			 i == 0		? g_tab == TAB_MAIN :
			 t == SLOT_CHAT ? g_tab == TAB_CHAT :
					  t == CMD_MAP && g_tab == TAB_MAP;
		const char *label = tab_label(i);

		ui_frame(x + 1, TABS_Y + 1, TAB_BUTTON_W - 2, UI_H - TABS_Y - 2,
			 1.0f, on);
		if (on)
			ui_fill(x + 4, TABS_Y + 4, x + TAB_BUTTON_W - 4,
				UI_H - 4, LIT);
		ui_print(x + (TAB_BUTTON_W - ui_print_width(label)) / 2,
			 TABS_Y + 3, label, on ? UI_GOLD : UI_WHITE);
	}
}

static void set_tab(int tab)
{
	if (tab != TAB_MAP) {
		g_last_tab = tab;
		g_map_from_guide = 0;
		if (g_wf)
			wf_shut();
	}
	g_tab = tab;
	map_on(tab == TAB_MAP);
	/* a tab of ours shows now, or once the page over it closes */
	if (g_ui && tab_page(tab)) {
		if (!g_main && !g_menu && !g_hp_page && !g_ev_page && !g_shop &&
		    !g_bags && !g_mog)
			show_tab_page();
		else
			g_tab_dirty = 1;
		on_tab(TAB_DEBUG);
		return;
	}
	if (g_ui && !g_main && tab != TAB_MAP)
		ui_show(0);
	if (tab != TAB_MAP && !g_main) {
		consoleSelect(g_text);
		consoleClear();
		show_tabs();
		if (tab == TAB_MAIN) {
			show_health();
			show_done();
			show_menu();
			if (g_hp_page)
				show_hp();
		} else if (tab >= TAB_CHAT && tab <= TAB_LS) {
			show_log(tab - TAB_CHAT);
		}
	}
	on_tab(TAB_DEBUG);
}

/* the number an event asks for, on the keyboard's number pad */
/*
 * An event asking for text (a password, a partner's name): the system
 * keyboard, 15 letters at most. Cancelled, it sends nothing typed, as
 * the PC client does.
 */
static void ask_text(void)
{
	SwkbdState kb;
	char text[16] = "";

	swkbdInit(&kb, SWKBD_TYPE_QWERTY, 2, 15);
	swkbdSetHintText(&kb, "Password");
	if (swkbdInputText(&kb, text, sizeof(text)) != SWKBD_BUTTON_CONFIRM)
		text[0] = 0;
	log_line("event text: %s\n", text);
	ev_give_string(text);
	run_event();
}

/*
 * An event asking for a number (a casket's combination, how many to buy):
 * our own digits on the bottom screen, as the PC client's. The system
 * keyboard would stop this thread, and with it the game, while the
 * offline server goes on. Left and right pick a digit, up and down change
 * it, A gives the number and B none.
 */
static int g_num_open, g_num_n, g_num_at;
static char g_num_digit[10];

static void num_row(int k, struct row *r)
{
	size_t at = 0;

	(void)k;
	for (int i = 0; i < g_num_n && at + 4 < sizeof(r->left); ++i) {
		if (i == g_num_at)
			at += (size_t)snprintf(r->left + at,
					       sizeof(r->left) - at, "[%c]",
					       g_num_digit[i]);
		else
			at += (size_t)snprintf(r->left + at,
					       sizeof(r->left) - at, " %c ",
					       g_num_digit[i]);
	}
}

static void show_number(void)
{
	struct row r = { "", "", 0 };

	if (g_ui) {
		page_list("Enter a number", "", 1, 0, 0, num_row, "",
			  "D-pad: change  A: OK  B: cancel");
		return;
	}
	num_row(0, &r);
	on_tab(TAB_MAIN);
	printf("\x1b[20;0HEnter a number: %s\x1b[K\n", r.left);
	on_tab(TAB_DEBUG);
}

static void ask_number(u32 down)
{
	long n = 0;

	if (!g_num_open) {
		g_num_open = 1;
		g_num_n = ev_number_digits();
		g_num_at = g_num_n - 1;
		memset(g_num_digit, '0', sizeof(g_num_digit));
		show_number();
		return;
	}
	down |= hidKeysDownRepeat() &
		(KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT);
	if (down & (KEY_DUP | KEY_DDOWN)) {
		int d = g_num_digit[g_num_at] - '0' + (down & KEY_DUP ? 1 : 9);

		g_num_digit[g_num_at] = (char)('0' + d % 10);
		effect(EFFECT_MOVE);
	}
	if (down & KEY_DLEFT && g_num_at > 0)
		--g_num_at;
	if (down & KEY_DRIGHT && g_num_at < g_num_n - 1)
		++g_num_at;
	if (!(down & (KEY_A | KEY_B))) {
		if (down & (KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT))
			show_number();
		return;
	}
	if (down & KEY_A)
		for (int i = 0; i < g_num_n; ++i)
			n = n * 10 + (g_num_digit[i] - '0');
	else
		n = -1;
	g_num_open = 0;
	log_line("event number: %ld\n", n);
	ev_give_number(n);
	page_closed();
	run_event();
}

/*
 * The game's controller functions, by the buttons' names as on the
 * Switch: A confirms (a target, then the command menu, then its item),
 * B cancels, the D-pad's left and right go from target to target, L is
 * Autorun, R the Soft Keyboard, X the Main Menu, SELECT the next tab, Y
 * the Map
 */
/*
 * Holding B a second gets out of anything: the event ends as if
 * cancelled, every page and box shuts and the screen is made again. What
 * was open goes to the log, to find what held it.
 */
#define ESCAPE_MS 1000
static void escape(void)
{
	log_line("held B: %d %d %d %d %d %d %d, %d %d, %lu, %d\n", g_main,
		 g_menu, g_menu_list, g_hp_page, g_ev_page, g_shop, g_bags,
		 ev_state(), ev_waiting(),
		 (unsigned long)(g_said_end - g_said_first), g_tab);
	ev_abort();
	run_event();
	if (g_main)
		shut_main();
	g_menu = g_menu_list = 0;
	g_hp_page = g_ev_page = g_sg = 0;
	if (g_shop == SHOP_MENUS)
		menus_close();
	g_shop = g_bags = g_mog = 0;
	g_noffer = 0;
	g_asked = g_priced = 0;
	macro_stop();
	g_follow_i = -1;
	forget_said();
	set_tab(g_tab);
	show_menu();
	show_health();
}

static int held_b(void)
{
	static u64 since;
	static int done;

	if (!(keys_held() & KEY_B)) {
		since = 0;
		done = 0;
		return 0;
	}
	if (!since)
		since = osGetTime();
	if (done || osGetTime() - since < ESCAPE_MS)
		return 0;
	done = 1;
	return 1;
}

/* the music's gaps, when it ran out while the card was busy */
static void log_music(void)
{
	u32 gaps, slowest;

	audio_gaps(&gaps, &slowest);
	if (gaps || slowest >= 100)
		log_line("  music: %lu gaps, slowest refill %lu ms\n",
			 (unsigned long)gaps, (unsigned long)slowest);
}

/* an effect played, the first few results logged */
static void effect(int number)
{
	static int logged;
	u64 from = svcGetSystemTick();
	int why = audio_effect(number);
	u32 ms = (u32)((svcGetSystemTick() - from) / (SYSCLOCK_ARM11 / 1000));

	if (ms > 5)
		log_line("sound %d: asked for in %lu ms\n", number,
			 (unsigned long)ms);
	if (logged < 8) {
		++logged;
		log_line("sound %d: %s\n", number,
			 !why		      ? "played" :
			 why == AUDIO_OFF     ? "no DSP" :
			 why == AUDIO_NO_FILE ? "not on the card" :
						"not decoded");
	}
}

/*
 * The zone's counts of what came (events, lines, actions...), which the
 * viewer keeps its own of. A new session starts them at 0, so they go on
 * from the last session's, and all the viewer has seen of them holds.
 * Kept once when a session ends, as a sign-in that fails may start the
 * zone again before it does.
 */
static struct zone_counts {
	u32 changes, nactions, shop_opens, appraisals, bought;
	u32 bag_changes, nchats, events, event_nums, event_answers;
	u32 ntalks, moved, mog_menus;
} g_counts;
static int g_counts_kept;

static void counts_keep(void)
{
	struct zone_counts c = {
		g_zone.changes,	      g_zone.nactions, g_zone.shop_opens,
		g_zone.appraisals,    g_zone.bought,   g_zone.bag_changes,
		g_zone.nchats,	      g_zone.events,   g_zone.event_nums,
		g_zone.event_answers, g_zone.ntalks,   g_zone.moved,
		g_zone.mog_menus,
	};

	if (g_counts_kept)
		return;
	g_counts = c;
	g_counts_kept = 1;
}

/* in the new session, the counts go on: the viewer is in the zone again */
static void counts_again(void)
{
	const struct zone_counts *c = &g_counts;

	if (g_counts_kept) {
		g_zone.changes = c->changes;
		g_zone.nactions = c->nactions;
		g_zone.shop_opens = c->shop_opens;
		g_zone.appraisals = c->appraisals;
		g_zone.bought = c->bought;
		g_zone.bag_changes = c->bag_changes;
		g_zone.nchats = c->nchats;
		g_zone.events = c->events;
		g_zone.event_nums = c->event_nums;
		g_zone.event_answers = c->event_answers;
		g_zone.ntalks = c->ntalks;
		g_zone.moved = c->moved;
		g_zone.mog_menus = c->mog_menus;
	}
	g_counts_kept = 0;
	g_net = 1;
	g_placed = 0;
	g_logout_ms = 0;
	g_rising = 0;
	g_leave = 0;
	g_retry_at = 0;
	g_retries = 0;
}

/* the session over: its counts kept, every page and box shut */
static void session_end(void)
{
	if (g_net)
		counts_keep();
	escape();
	if (g_net)
		xi_zone_stop(&g_zone);
	g_net = 0;
	g_lost = 0;
	g_signing = 0;
	g_retry_at = 0;
}

/* Signs in again where the connection was lost, as the title does */
static void reconnect(void)
{
	session_end();
	log_line("signing in again, try %d\n", g_retries + 1);
	if (!net_start()) {
		if (++g_retries < RETRIES)
			g_retry_at = osGetTime() + RETRY_MS;
		return;
	}
	counts_again();
}

static void pad(u32 down)
{
	/* a fish on the line takes the buttons (fishing()) */
	if (fish_fighting())
		return;
	int paged = g_hp_page || g_main || g_menu || g_ev_page || g_shop ||
		    g_bags || g_mog || ev_state() == EV_ASK;

	if (held_b()) {
		escape();
		return;
	}
	/* L on the chat keyboard: where the line goes, not autorun */
	if (kb_is_open() && !g_chr_searching && !g_wf && down & KEY_L) {
		g_zoomed = 1;
		chat_mode_next();
		return;
	}
	if (kb_is_open() && down & KEY_B && g_wf) {
		wf_shut();
		return;
	}
	if (kb_is_open() && down & KEY_B) {
		kb_close();
		g_tell_to[0] = 0;
		g_tab_dirty = 1;
		if (g_chr_searching) {
			g_chr_searching = 0;
			show_main();
		}
		return;
	}
	/* a macro's sub-target being picked takes the D-pad, A and B */
	if (g_st_open) {
		subtarget_pad(down);
		return;
	}
	/* ZL or ZR held: the D-pad and face buttons are the hotbar's */
	if (g_hb_layer >= 0) {
		if (hotbar_press(down))
			return;
		down &= ~(u32)(KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT |
			       KEY_A | KEY_B | KEY_X | KEY_Y);
	}
	/* the game's map shown: the D-pad (and A and B in its list) is its */
	if (!paged && g_tab == TAB_MAP && g_map && g_gmap && g_hb_layer < 0) {
		int list = g_gmap_list || g_wf;

		if (gmap_pad(down, keys_held()))
			down &= ~(u32)(KEY_DUP | KEY_DDOWN | KEY_DLEFT |
				       KEY_DRIGHT | (list ? KEY_A | KEY_B : 0));
	}
	/* the menus' sounds, as the game's */
	if (paged && down & (KEY_DUP | KEY_DDOWN))
		effect(EFFECT_MOVE);
	else if (paged && down & KEY_A)
		effect(EFFECT_CONFIRM);
	else if (paged && down & KEY_B)
		effect(EFFECT_CANCEL);
	else if (down & KEY_X)
		effect(EFFECT_CONFIRM);
	/* in a menu, the D-pad held goes on (hidSetRepeatParameters) */
	if ((g_hp_page || g_main || g_menu || g_ev_page || g_shop || g_bags ||
	     g_mog) &&
	    g_hb_layer < 0)
		down |= hidKeysDownRepeat() &
			(KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT);
	/* an event asking for a number: our own digits */
	if (ev_state() == EV_NUMBER) {
		ask_number(down);
		return;
	}
	if (g_num_open) {
		g_num_open = 0;
		page_closed();
	}
	if (ev_state() == EV_STRING) {
		ask_text();
		return;
	}
	/* an event waiting on the server: the buttons wait too */
	if (ev_waiting())
		return;
	/* an event waiting on us takes the buttons */
	if (ev_state() == EV_TEXT || ev_state() == EV_ASK) {
		ev_pad(down);
		return;
	}
	/* a prompt's answer comes before the lines said about it */
	if (g_res_prompt && down & (KEY_A | KEY_B)) {
		/* 0 accepts, 1 declines (0x01A's RaiseMenu, TractorMenu) */
		xi_zone_use(&g_zone, g_login.character, g_zone.self_index,
			    g_res_prompt == 1 ? XI_RAISE : XI_TRACTOR,
			    down & KEY_A ? 0 : 1);
		say_long(down & KEY_A ? "You accept." : "You decline.");
		g_res_prompt = 0;
		show_menu();
		return;
	}
	if (g_pf_prompt && down & (KEY_A | KEY_B)) {
		pf_answer(!!(down & KEY_A));
		show_menu();
		return;
	}
	if (g_invite_prompt && down & (KEY_A | KEY_B)) {
		xi_zone_invite_answer(&g_zone, !!(down & KEY_A));
		say_long(down & KEY_A ? "You join the party." :
					"You decline the invite.");
		g_invite_prompt = 0;
		show_menu();
		return;
	}
	if (g_trade_prompt && down & (KEY_A | KEY_B)) {
		xi_zone_trade_answer(&g_zone, down & KEY_A ? XI_TRADE_OPEN :
							     XI_TRADE_CANCEL);
		g_trade_prompt = 0;
		show_menu();
		return;
	}
	if (!g_hp_page && !g_main && !g_menu && !g_shop && !g_bags && !g_mog &&
	    said_pad(down))
		return;
	if (g_shop) {
		shop_pad(down);
		return;
	}
	if (g_bags) {
		bags_pad(down);
		return;
	}
	if (g_mog) {
		mog_pad(down);
		return;
	}
	if (g_hp_page) {
		hp_pad(down);
		return;
	}
	if (g_main) {
		main_pad(down);
		return;
	}
	if (down & KEY_X) {
		open_main();
		return;
	}
	if (g_menu) {
		menu_pad(down);
		return;
	}
	/* A targets the nearest, then opens the menu: at once with none near */
	if (down & KEY_A) {
		int had = g_target >= 0 || we_are_dead();

		if (!had)
			step_target(1);
		if (had && g_target == MH_DOOR && g_zone.in_mog_house)
			door_open();
		else if (had && npc(g_target))
			talk_to(g_target);
		else if (had || g_target < 0)
			open_menu();
	}
	if (down & KEY_B && g_map_from_guide && g_tab == TAB_MAP) {
		g_map_from_guide = 0;
		set_tab(TAB_MAIN);
		g_menu = 0;
		page_enter(MAIN_CHR_GUIDE);
		show_main();
		return;
	}
	if (down & KEY_B && !g_engaged)
		g_target = -1;
	else if (down & KEY_B)
		for (int i = 0; i < XI_ENTITIES; ++i)
			if (g_zone.entity[i].seen &&
			    g_zone.entity[i].id == g_fought)
				g_target = i;
	if ((down & (KEY_DLEFT | KEY_DRIGHT)) && !g_engaged)
		step_target(down & KEY_DRIGHT ? 1 : -1);
	if ((down & (KEY_DUP | KEY_DDOWN)) && !g_engaged)
		step_party(down & KEY_DDOWN ? 1 : -1);
	/* L let go, when it was not held to zoom: autorun */
	if (keys_up() & KEY_L) {
		if (!g_zoomed)
			g_autorun = !g_autorun;
		else if (g_lens != g_lens_saved)
			config_save();
		g_zoomed = 0;
	}
	/* SELECT: Main, Map and Chat in turn */
	if (down & KEY_SELECT)
		set_tab(g_tab == TAB_MAIN ? TAB_MAP :
			g_tab == TAB_MAP  ? TAB_CHAT :
					    TAB_MAIN);
	if (down & KEY_Y)
		set_tab(g_tab == TAB_MAP ? g_last_tab : TAB_MAP);
	if (down &
	    (KEY_A | KEY_B | KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT)) {
		show_menu();
		show_health();
	}
}

/*
 * A touch of a page of ours: a row is the cursor's, and touched again,
 * chosen, as A chooses it
 */
/*
 * a tab touched: Config's or Emote's page opened with the tabs under
 * it, a tab shown, or any other menu opened as the Main Menu opens it
 */
static void tab_touch(int px)
{
	int what = tab_at(px);

	if (what < 0)
		set_tab(TAB_MAIN);
	else if (what == CMD_CONFIG)
		open_config();
	else if (what == CMD_EMOTES)
		open_emotes();
	else if (what == SLOT_CHAT)
		set_tab(TAB_CHAT);
	else if (what == CMD_MAP)
		set_tab(TAB_MAP);
	else {
		open_main();
		g_cmd = what;
		g_cmd_page = what >= CMD_XSQUAD;
		cmd_open();
		if (g_main)
			show_main();
	}
}

static void ui_touch(int px, int py)
{
	u8 top[DOS], slots[XI_BAG_SLOTS];
	int k;

	if (!g_main && !g_menu && !g_hp_page && !g_ev_page && !g_shop &&
	    !g_bags && !g_mog) {
		if (py >= TABS_Y)
			tab_touch(px);
		else if (stick_at(px, py))
			stick_press(stick_at(px, py));
		else if (g_tab == TAB_MAIN && pin_to_touch(px, py))
			;
		else if (chat_mode_at(px, py))
			chat_mode_next();
		/* the log touched: the keyboard, to say a line */
		else if (!party_touch(px, py) && py >= g_log_y &&
			 tab_page(g_tab) && !kb_is_open())
			say_line();
	} else if (py >= TABS_Y && ((g_main == MAIN_CONFIG && g_config_tab) ||
				    (g_main == MAIN_EMOTE && g_emote_tab))) {
		/* the tabs under Config or Emotes: another one shuts it */
		k = tab_at(px);
		if (k != (g_main == MAIN_CONFIG ? CMD_CONFIG : CMD_EMOTES)) {
			g_config_tab = 0;
			shut_main();
			tab_touch(px);
		}
	} else if (g_main == MAIN_TOP) {
		cmd_touch(px, py);
	} else if (g_main == MAIN_HOTBAR && g_hb_tab == HB_TAB_LIBRARY) {
		lib_touch(px, py);
	} else if (g_main == MAIN_WORN && g_ui) {
		k = worn_cell_at(px, py);
		if (k >= 0 && g_cell_slot[k] == g_main_at) {
			main_pad(KEY_A);
		} else if (k >= 0) {
			g_main_at = g_cell_slot[k];
			show_main();
		}
	} else if (g_main == MAIN_CHR_GUIDE) {
		if (chr_guide_tap(px, py))
			show_main();
	} else if (g_main == MAIN_ITEMS || g_main == MAIN_WORN ||
		   g_main == MAIN_PICK || g_main >= MAIN_QUESTS) {
		k = page_row_at(px, py,
				g_main == MAIN_ITEMS	? inventory(slots) :
				g_main == MAIN_WORN	? 16 :
				g_main == MAIN_PICK	? g_npick :
				g_main == MAIN_PARTY	? party_rows() :
				hotbar_page(g_main)	? hotbar_rows() :
				xifo_page(g_main)	? xifo_rows() :
				g_main >= MAIN_CHR_HOME ? chr_page_rows() :
							  log_page_rows(),
				g_main_top);
		if (xifo_page(g_main) && xifo_heading(k))
			k = -1;
		if (k >= 0 && k == g_main_at) {
			main_pad(KEY_A);
		} else if (k >= 0) {
			g_main_at = k;
			show_main();
		}
	} else if (g_ev_page) {
		const char *list;
		int n, at;

		ev_choice(&list, &n, &at);
		k = page_row_at(px, py, n, g_ev_top);
		if (k >= 0 && k == g_ev_at) {
			ev_pad(KEY_A);
		} else if (k >= 0) {
			g_ev_at = k;
			show_ev_page();
		}
	} else if (g_hp_page) {
		k = page_row_at(px, py, g_hp_page == 1 ? 3 : g_hp_n, g_hp_top);
		if (k >= 0 && k == g_hp_at) {
			hp_pad(KEY_A);
		} else if (k >= 0) {
			g_hp_at = k;
			show_hp();
		}
	} else if (g_bags) {
		bags_touch(px, py);
	} else if (g_mog) {
		mog_touch(px, py);
	} else if (g_menu) {
		k = page_row_at(px, py, g_menu_list ? g_menu_n : menu_top(top),
				g_menu_top);
		if (k >= 0 && k == g_menu_at) {
			menu_pad(KEY_A);
		} else if (k >= 0) {
			g_menu_at = k;
			if (g_menu_list &&
			    !(g_menu_list == DO_MAGIC && g_magic_kind >= 0))
				g_list_at[g_menu_list] = k;
			show_menu();
		}
	}
}

/*
 * The keyboard's touches: begun, moved and let go, off the tabs and the
 * party; Send says the line where the tab is. 1 if it took this one.
 */
static int kb_touches(u32 down)
{
	static int touching;
	static touchPosition last;
	struct card c[CARDS];
	int held = !!(keys_held() & KEY_TOUCH);

	/* Find's keys are over the map, which is not the UI's page */
	if (!kb_is_open() || (!ui_shown() && !g_wf) ||
	    (g_main && !g_chr_searching) || g_menu) {
		touching = 0;
		return 0;
	}
	if (down & KEY_TOUCH) {
		hidTouchRead(&last);
		if (last.py >= TABS_Y ||
		    (last.py < CARDS_H && party_cards(c)) ||
		    (g_wf && last.py < WF_KB_Y))
			return 0;
		/* the log beside the flick keys touched again: shut them */
		if (!kb_is_full() && !g_chr_searching && !g_wf &&
		    last.px < KB_X && last.py >= g_log_y &&
		    last.py < g_typed_y) {
			kb_close();
			g_tab_dirty = 1;
			return 1;
		}
		/* the typed line: where it goes, the next kind */
		if (!g_chr_searching && last.px >= g_typed_x &&
		    last.px < g_typed_x + g_typed_w && last.py >= g_typed_y &&
		    last.py < g_typed_y + LOG_ROW_H) {
			chat_mode_next();
			return 1;
		}
		touching = 1;
		kb_touch(KB_DOWN, last.px, last.py);
	} else if (touching && held) {
		hidTouchRead(&last);
		kb_touch(KB_MOVE, last.px, last.py);
	} else if (touching) {
		int sent = kb_touch(KB_UP, last.px, last.py);

		touching = 0;
		if (sent && g_chr_searching) {
			snprintf(g_chr_query, sizeof(g_chr_query), "%s",
				 kb_text());
			g_chr_searching = 0;
			kb_close();
			chr_list();
			g_main_at = g_main_top = 0;
		} else if (sent && g_wf) {
			/* the typed places listed whole, the keys put away */
			kb_close();
			g_wf = WF_LISTED;
		} else if (sent) {
			say_to(say_kind(), kb_text());
			kb_close();
		}
		if (g_main)
			show_main();
	} else {
		return 0;
	}
	g_tab_dirty = 1;
	return 1;
}

/* R held this long on a page that sets slots no longer pages it */
#define R_PAGE_MS 500

/*
 * R on a page that sets slots (binds): it pages the list as it is let
 * go, unless a button was pressed with it. For R's doubled layer the
 * tap before has paged already, so the cursor goes back to the entry it
 * was on, and forward again if no slot was set. Returns down, with R
 * taken out or put in.
 */
static u32 bind_paging(u32 down, int binds)
{
	static u64 pressed;
	static int waiting, tapped, back;
	static int from[2], to[2];
	static u32 was_page;
	int *at = g_main ? &g_main_at : &g_menu_at;
	int *top = g_main ? &g_main_top : &g_menu_top;
	u32 page = g_main ? (u32)g_main << 16 | (u32)g_hb_tab :
			    0x80000000u | (u32)g_menu_list << 16 |
				    (u32)(g_magic_kind + 1);

	if (!binds || page != was_page)
		waiting = tapped = back = 0;
	was_page = page;
	if (!binds)
		return down;
	if (down & KEY_R) {
		down &= ~(u32)KEY_R;
		waiting = 1;
		pressed = osGetTime();
		back = tapped && g_hb_layer == 5;
		if (back) {
			to[0] = *at;
			to[1] = *top;
			*at = from[0];
			*top = from[1];
			g_main ? show_main() : show_menu();
		}
		tapped = 0;
	}
	if (down & ~(u32)KEY_TOUCH)
		waiting = tapped = 0;
	if (!waiting || keys_held() & KEY_R)
		return down;
	waiting = 0;
	if (back) {
		*at = to[0];
		*top = to[1];
		g_main ? show_main() : show_menu();
	}
	if (osGetTime() - pressed < R_PAGE_MS) {
		from[0] = *at;
		from[1] = *top;
		tapped = !back;
		down |= KEY_R;
	}
	return down;
}

static void keys(u32 down)
{
	int hotbar = g_net && g_walking;
	int clear = !g_hp_page && !g_ev_page && !g_shop && !g_bags && !g_mog &&
		   ev_state() != EV_ASK && !kb_is_open() && !g_gmap_list &&
		   !g_wf && !g_st_open;
	int binds = clear && bind_page();
	/* the other menus and lists page with R */
	int r_ok = clear && ((!g_main && !g_menu) || binds);

	g_hb_layer = hotbar ? hb_layer(keys_held(), down, osGetTime(), r_ok) :
			      -1;
	if (hotbar)
		pad(bind_paging(down, binds));
	if (g_touch_held && !(keys_held() & KEY_TOUCH))
		g_touch_held = 0;
	cmd_press();
	if (!g_touch_held && kb_touches(down))
		down &= ~(u32)KEY_TOUCH;
	if (down & KEY_TOUCH && !g_touch_held) {
		touchPosition t;

		hidTouchRead(&t);
		int tab = t.px / 8 / TAB_WIDTH;
		/* signed in, the tabs' row, and elsewhere on the Debug tab: */
		int debug = !g_net || g_tab == TAB_DEBUG;

		if (g_tab == TAB_MAP && g_map && g_gmap && g_ui &&
		    t.py >= TABS_Y && !g_main)
			tab_touch(t.px);
		else if (ui_shown())
			ui_touch(t.px, t.py);
		else if (g_net && t.py >= 28 * 8 && !g_main && tab >= TABS - 1)
			open_config();
		else if (g_net && t.py >= 28 * 8 && !g_main)
			set_tab(tab);
		else if (g_map && g_gmap)
			; /* gmap_touch() below */
		else if (debug && t.py < 40)
			ask_zone();
		else if (debug && t.px < 160)
			anim_far_on = !anim_far_on;
		else if (debug)
			g_far = g_far >= 240.0f ? 60.0f : g_far * 2.0f;
	}
	if (g_map && g_gmap && !ui_shown() && !g_touch_held)
		gmap_touch();
	/* the D-pad is the game's while we walk our character */
	if (g_net && g_walking)
		down &= ~(u32)(KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT);
	if (down & KEY_DUP)
		g_speed *= 2.0f;
	if (down & KEY_DDOWN)
		g_speed = fmaxf(1.0f, g_speed / 2.0f);
	if (down & KEY_DLEFT)
		g_lod = fmaxf(8.0f, g_lod / 2.0f);
	if (down & KEY_DRIGHT)
		g_lod = fminf(1024.0f, g_lod * 2.0f);
	if (hotbar)
		return;
	if (down & KEY_ZL)
		g_chars_on = !g_chars_on;
	/* in the zone server's hands: back to our character */
	if ((down & KEY_ZR) && g_net) {
		to_self();
	} else if (down & KEY_ZR) {
		/* the animated characters, around a point ten units ahead */
		float f[3], at[3];

		forward(f);
		for (int i = 0; i < 3; ++i)
			at[i] = g_pos[i] + 10.0f * f[i];
		anim_place(at);
	}
}

/*
 * Over the world on the top screen, as the game's own windows are, small
 * enough to keep the view clear: ours at the foot of its right side (HP,
 * MP and TP, each number over its bar; our name is on the party's card)
 * and the target's above it, lit while we fight it. Made each frame, as
 * the world under them is drawn each frame. The party is on the bottom
 * screen. The cross hotbar is in the middle.
 */
#define HUD_W 96
#define HUD_X (UI_TOP_W - 4 - HUD_W)
#define HUD_H 24
#define HUD_Y (UI_H - 4 - HUD_H)
#define TARGET_H 22
#define HUD_SHADE 0x10182890u

static void hud_box(float x, float y, float w, float h, int lit)
{
	ui_fill(x + 2, y + 2, x + w - 2, y + h - 2, HUD_SHADE);
	ui_frame(x, y, w, h, 1.0f, lit);
}

static void hud_window(float x, float y, float h, int lit)
{
	hud_box(x, y, HUD_W, h, lit);
}

/*
 * A battlefield's time left (0x075), at the top of the middle: red once
 * its warning has come
 */
/*
 * A battlefield's progress bars under the line at the top left, each its
 * name and how far along it is, and its fence's dots
 */
#define FIELD_BAR_W 110.0f

static void field_extra(void)
{
	const struct xi_zone *z = &g_zone;
	u32 dot = z->fence_blue ? 0x4C8CFFD0u : 0xFF5040D0u;

	for (int k = 0; k < g_nfence_dots; ++k)
		ui_fill(g_fence_dot[k][0] - 1.5f, g_fence_dot[k][1] - 1.5f,
			g_fence_dot[k][0] + 1.5f, g_fence_dot[k][1] + 1.5f,
			dot);
	if (!z->nfield_bars)
		return;
	hud_box(4, 28, FIELD_BAR_W + 12, 6 + 22 * z->nfield_bars, 0);
	for (int k = 0; k < z->nfield_bars; ++k) {
		const struct xi_field_bar *b = &z->field_bar[k];
		float y = 31 + 22 * k;
		u32 v = b->value > 100 ? 100 : b->value;

		ui_print_small(10, y, b->name, UI_WHITE);
		ui_fill(10, y + 15, 10 + FIELD_BAR_W, y + 18, 0x00000080u);
		ui_fill(10, y + 15, 10 + FIELD_BAR_W * v / 100.0f, y + 18,
			0x60C0E8FFu);
	}
}

static void field_timer(void)
{
	u64 now = osGetTime();
	u32 left;
	char s[24];
	float w;

	if (!g_zone.field_end || now >= g_zone.field_end)
		return;
	left = (u32)((g_zone.field_end - now + 999) / 1000);
	snprintf(s, sizeof(s), "Time %lu:%02lu", (unsigned long)(left / 60),
		 (unsigned long)(left % 60));
	w = ui_small_width(s) + 12;
	hud_box((UI_TOP_W - w) / 2, 4, w, 20, 0);
	ui_print_small((UI_TOP_W - w) / 2 + 6, 7, s,
		       g_zone.field_warn && now >= g_zone.field_warn ?
			       HURT_COLOUR :
			       UI_WHITE);
}

/*
 * Our pet (0x068), at the left of our own window as the game puts it
 * under our line: its name and HP percent, its HP bar and its TP
 */
static void pet_window(float x, float y)
{
	const struct xi_pet *p = &g_zone.pet;
	char v[12], name[20];
	float w;

	if (!p->index)
		return;
	hud_window(x, y, HUD_H, g_target == p->index);
	snprintf(v, sizeof(v), "%u%%", p->hpp);
	w = ui_small_width(v);
	ui_print_small(x + 91 - w, y + 4, v, UI_WHITE);
	snprintf(name, sizeof(name), "%s", p->name);
	fit_small(name, sizeof(name), 82 - w);
	ui_print_small(x + 5, y + 4, name, UI_WHITE);
	gauge(x + 5, y + 17, 56, 3, p->hpp, 100, HP_COLOUR);
	gauge(x + 65, y + 17, 26, 3, p->tp, TP_MOST, TP_COLOUR);
}

/*
 * The cross hotbar over the world: two pairs of diamonds, ZL's on the
 * left and ZR's on the right, each pair a D-pad's four slots and the
 * face buttons'. The layer held is lit, and its slots' names show in the
 * other pair's place, to keep the world above clear. A spell shows its
 * element, an item its icon, anything else its name's first letters.
 * R's layers show only while held, at the right over the crossbar, by
 * the R button (rbar()).
 */
#define XB_SLOT 15.0f
#define XB_DIAMOND (3 * XB_SLOT)
#define XB_PAIR (2 * XB_DIAMOND + 4)
#define XB_W (2 * XB_PAIR + 4)
#define XB_X ((UI_TOP_W - XB_W) / 2)
#define XB_Y (UI_H - 20 - XB_DIAMOND)
#define XB_LINE 13 /* the small letters' */

/* where each of a diamond's four slots is, in slots from its corner */
static const float xb_place[4][2] = { { 1, 0 }, { 2, 1 }, { 1, 2 }, { 0, 1 } };

static const u32 xb_kind_colour[HB_KINDS] = {
	0,	     0x3C64B4FFu, 0xB4783CFFu, 0x8C64B4FFu,
	0xB43C3CFFu, 0x3C8C64FFu, 0x3C9C9CFFu,
};

static void xb_slot(float x, float y, const struct hb_slot *s, int lit)
{
	static const char *const element[8] = {
		"elfire",   "elice",   "elwind", "elearth",
		"elthunde", "elwater", "elholy", "eldark",
	};
	float e = XB_SLOT - 1;
	const u8 *r;
	char text[8];
	u32 wait;

	ui_fill(x, y, x + XB_SLOT, y + XB_SLOT, lit ? UI_GOLD : 0x9090A0A0u);
	ui_fill(x + 1, y + 1, x + e, y + e, 0x101828D0u);
	if (!s->kind)
		return;
	r = s->kind == HB_MAGIC ? spell_row(s->id) : NULL;
	if (r && r[6] < 8) {
		ui_image(x + 1, y + 1, x + e, y + e, element[r[6]], 0, 0, 16,
			 16);
	} else if (s->kind == HB_ITEM && icon_cell(s->id) >= 0) {
		int cell = icon_cell(s->id);
		float u = (float)(cell % (ICON_TEX / ICON_PX) * ICON_PX);
		float v = (float)(cell / (ICON_TEX / ICON_PX) * ICON_PX);

		ui_image(x + 1, y + 1, x + e, y + e, "icons", u, v, u + ICON_PX,
			 v + ICON_PX);
	} else {
		ui_fill(x + 1, y + 1, x + e, y + e, xb_kind_colour[s->kind]);
		snprintf(text, sizeof(text), "%.2s", slot_name(s));
		ui_print_small(x + (XB_SLOT - ui_small_width(text)) / 2, y + 1,
			       text, UI_WHITE);
	}
	if (slot_ready(s, &wait))
		return;
	ui_fill(x + 1, y + 1, x + e, y + e, 0x000000A0u);
	if (wait) {
		snprintf(text, sizeof(text), "%lu",
			 (unsigned long)((wait + 999) / 1000));
		ui_print_small(x + (XB_SLOT - ui_small_width(text)) / 2, y + 1,
			       text, UI_WHITE);
	}
}

/* a D-pad slot's mark: its diamond in dots, slot k's lit */
static void xb_mark(float x, float y, int k)
{
	for (int d = 0; d < 4; ++d) {
		float dx = x + xb_place[d][0] * 2.5f,
		      dy = y + xb_place[d][1] * 2.5f;

		ui_fill(dx, dy, dx + 2, dy + 2, d == k ? UI_GOLD : 0x9090A0C0u);
	}
}

/*
 * The held layer's eight slots by name, in the place of a pair whose
 * diamonds' top left is x, top: the D-pad's in the left column, the
 * face buttons' in the right
 */
static void xb_names(int layer, float x, float top)
{
	static const char *const face[4] = { "X", "A", "B", "Y" };
	float y = top - 14, col = (XB_PAIR - 8) / 2;
	char text[24];

	hud_box(x, y, XB_PAIR, XB_DIAMOND + 14, 1);
	for (int k = 0; k < HB_SLOTS; ++k) {
		const struct hb_slot *s = hb_slot(&g_hb, layer, k);
		float cx = x + 4 + (k / 4) * col,
		      cy = y + 4 + (k % 4) * XB_LINE;
		u32 wait;

		if (k < 4)
			xb_mark(cx, cy + 3, k);
		else
			ui_print_small(cx, cy, face[k - 4], UI_GOLD);
		if (!s->kind)
			continue;
		snprintf(text, sizeof(text), "%s", slot_name(s));
		fit_small(text, sizeof(text), col - 10);
		ui_print_small(cx + 9, cy, text,
			       slot_ready(s, &wait) ? UI_WHITE : UI_GREY);
	}
}

static void crossbar(void)
{
	int held = g_hb_layer < 4 ? g_hb_layer : -1;

	if (!g_xb_shown && held < 0)
		return;
	for (int side = 0; side < 2; ++side) {
		int layer = held == side + 2 ? held : side;
		int lit = held == layer;
		float x = XB_X + side * (XB_PAIR + 4);
		const char *name = keys_named(hb_layer_name(layer));

		if (held >= 0 && !lit) {
			xb_names(held, x, XB_Y);
			continue;
		}
		ui_print_small(x + (XB_PAIR - ui_small_width(name)) / 2,
			       XB_Y - 14, name, lit ? UI_GOLD : UI_WHITE);
		for (int k = 0; k < HB_SLOTS; ++k) {
			float dx = x + (k / 4) * (XB_DIAMOND + 4);

			xb_slot(dx + xb_place[k % 4][0] * XB_SLOT,
				XB_Y + xb_place[k % 4][1] * XB_SLOT,
				hb_slot(&g_hb, layer, k), lit);
		}
	}
}

/*
 * R's layer held: its pair at the right, its names above it, over the
 * status icons while it shows
 */
static void rbar(void)
{
	float x = UI_TOP_W - 4 - XB_PAIR, y = XB_Y - 17 - XB_DIAMOND;
	const char *name = keys_named(hb_layer_name(g_hb_layer));

	if (g_hb_layer < 4)
		return;
	ui_print_small(x + (XB_PAIR - ui_small_width(name)) / 2, y - 14, name,
		       UI_GOLD);
	for (int k = 0; k < HB_SLOTS; ++k) {
		float dx = x + (k / 4) * (XB_DIAMOND + 4);

		xb_slot(dx + xb_place[k % 4][0] * XB_SLOT,
			y + xb_place[k % 4][1] * XB_SLOT,
			hb_slot(&g_hb, g_hb_layer, k), 1);
	}
	xb_names(g_hb_layer, x, y - 16 - XB_DIAMOND);
}

static u32 name_colour(int i)
{
	const struct xi_entity *e = &g_zone.entity[i];

	return crystal(e)   ? 0x50E6FFFFu :
	       e->is_player ? 0x8CBEFFFFu :
	       e->monster   ? 0xFF6E5AFFu :
			      0x8CFF8CFFu;
}

/*
 * What is said, in a window across the foot of the top screen as the
 * game's: who says it, then TALK_LINES lines a page, wrapped to fit
 */
#define TALK_LINES 4
#define TALK_LINE_H 15
#define TALK_W (UI_TOP_W - 8)
#define TALK_H (24 + TALK_LINES * TALK_LINE_H)
#define TALK_MOST 48
#define SUB_SHADE 0x10182860u
static char g_wrapped[TALK_MOST][96], g_wrapped_of[1024];
static int g_nwrapped;

/* s in lines of at most w pixels, broken at spaces and at '\n' */
static void wrap_talk(const char *s, float w)
{
	char line[96];
	int n = 0;

	if (!strcmp(s, g_wrapped_of))
		return;
	snprintf(g_wrapped_of, sizeof(g_wrapped_of), "%s", s);
	g_nwrapped = 0;
	line[0] = 0;
	while (g_nwrapped < TALK_MOST) {
		const char *end = s + strcspn(s, "\n ");
		char word[96];

		snprintf(word, sizeof(word), "%.*s", (int)(end - s), s);
		if (n && ui_print_width(line) + ui_char_width(' ') +
					 ui_print_width(word) >
				 w) {
			snprintf(g_wrapped[g_nwrapped++], 96, "%s", line);
			n = 0;
			line[0] = 0;
		}
		n += snprintf(line + n, sizeof(line) - n, "%s%s", n ? " " : "",
			      word);
		if (n >= (int)sizeof(line))
			n = sizeof(line) - 1;
		if (!*end || *end == '\n') {
			if (g_nwrapped < TALK_MOST)
				snprintf(g_wrapped[g_nwrapped++], 96, "%s",
					 line);
			n = 0;
			line[0] = 0;
			if (!*end)
				break;
		}
		s = end + 1;
	}
}

/*
 * A page shown long enough moves on as A would, after Config's NPC text
 * or player text time. A question waits for its answer.
 */
static void talk_moves_on(const char *text, int page, int player)
{
	static char shown[64];
	static int shown_page = -1;
	static u64 since;
	int secs = player ? g_player_text_s : g_npc_text_s;
	u64 now = osGetTime();

	if (page != shown_page || strncmp(shown, text, sizeof(shown) - 1)) {
		snprintf(shown, sizeof(shown), "%s", text);
		shown_page = page;
		since = now;
		return;
	}
	if (!secs || now - since < (u64)secs * 1000)
		return;
	shown_page = -1;
	if (ev_state() == EV_TEXT)
		++g_talk_page;
	else
		said_pad(KEY_A);
}

/*
 * A cutscene's line, as a subtitle: only as tall as its page's text and
 * more see-through, to leave the scene in view
 */
static void talk_subtitle(const char *by, int page, int pages)
{
	int first = page * TALK_LINES, n = g_nwrapped - first, head;
	float y;

	n = n > TALK_LINES ? TALK_LINES : n < 1 ? 1 : n;
	head = by[0] ? TALK_LINE_H : 0;
	y = UI_H - head - n * TALK_LINE_H - 6;
	ui_fill(0, y, UI_TOP_W, UI_H, SUB_SHADE);
	if (by[0])
		ui_print(14, y + 2, by, UI_GOLD);
	for (int k = 0; k < n && first + k < g_nwrapped; ++k)
		ui_print(14, y + 2 + head + k * TALK_LINE_H,
			 g_wrapped[first + k], UI_WHITE);
	ui_print(TALK_W - 10, UI_H - TALK_LINE_H - 2,
		 page + 1 < pages ? "v" : "A", UI_GREY);
}

/* 1 when a line shows, drawn over the world */
static int talk_window(void)
{
	const char *text, *list, *by = "";
	int n, at, page = 0, pages, moves = 0, player = 0;
	float y = UI_H - TALK_H - 4;

	if (ev_state() == EV_TEXT) {
		text = ev_text();
		page = g_talk_page;
		moves = 1;
		if (ev_speaker())
			by = ev_name_of(ev_speaker());
	} else if (ev_state() == EV_ASK) {
		text = ev_choice(&list, &n, &at);
		if (ev_speaker())
			by = ev_name_of(ev_speaker());
	} else if (ev_waiting()) {
		text = "Please wait...";
		if (ev_speaker())
			by = ev_name_of(ev_speaker());
	} else if (g_said_first != g_said_end) {
		text = g_said[g_said_first % SAID_LINES].text;
		by = g_said[g_said_first % SAID_LINES].by;
		player = g_said[g_said_first % SAID_LINES].player;
		page = g_said_page;
		moves = 1;
	} else {
		return 0;
	}
	wrap_talk(text, TALK_W - 20);
	pages = (g_nwrapped + TALK_LINES - 1) / TALK_LINES;
	if (ev_state() == EV_TEXT && page >= pages) {
		/* the last page read: the script goes on */
		g_talk_page = 0;
		ev_next();
		return 1;
	}
	if (page >= pages)
		page = pages ? pages - 1 : 0;
	if (ev_state() != EV_TEXT && ev_state() != EV_ASK)
		g_said_pages = pages;
	if (moves)
		talk_moves_on(text, page, player);
	if (g_in_cutscene && ev_state() != EV_ASK) {
		talk_subtitle(by, page, pages);
		return 1;
	}
	ui_fill(4, y, 4 + TALK_W, y + TALK_H, HUD_SHADE);
	ui_frame(4, y, TALK_W, TALK_H, 1.0f, 1);
	if (by[0])
		ui_print(14, y + 4, by, UI_GOLD);
	for (int k = 0; k < TALK_LINES; ++k) {
		int line = page * TALK_LINES + k;

		if (line < g_nwrapped)
			ui_print(14, y + 20 + k * TALK_LINE_H, g_wrapped[line],
				 UI_WHITE);
	}
	if (ev_state() != EV_ASK)
		ui_print(TALK_W - 10, y + TALK_H - 18,
			 page + 1 < pages ? "v" : "A", UI_GREY);
	return 1;
}

/*
 * The item under the cursor of the page that shows: a shop's, our bags',
 * a trade's, the items' or what to wear; 0 for none
 */
static u16 detail_item(void)
{
	u8 slots[XI_BAG_SLOTS];
	int n;

	if (g_shop == SHOP_BUY && g_shop_at < g_zone.nshop)
		return g_zone.shop[g_shop_at].item;
	if (g_shop == SHOP_SELL && g_shop_at < g_nsell)
		return g_zone.bag[0][g_sell_slots[g_shop_at]].id;
	if (g_bags && g_bag_at < g_nbag)
		return g_zone.bag[g_bag][g_bag_slots[g_bag_at]].id;
	if (g_menu && g_menu_list == DO_TRADE && g_menu_at < g_menu_n &&
	    g_menu_ids[g_menu_at])
		return g_zone.bag[0][g_menu_ids[g_menu_at]].id;
	if (g_main == MAIN_ITEMS) {
		n = inventory(slots);
		return g_main_at < n ? g_zone.bag[0][slots[g_main_at]].id : 0;
	}
	if (g_main == MAIN_WORN && g_main_at < 16) {
		const struct xi_worn *w = &g_zone.worn[g_main_at];

		return w->slot && w->bag < XI_BAGS && w->slot < XI_BAG_SLOTS ?
			       g_zone.bag[w->bag][w->slot].id :
			       0;
	}
	if (g_main == MAIN_PICK && g_main_at < g_npick &&
	    g_pick[g_main_at].bag != PICK_REMOVE)
		return g_zone.bag[g_pick[g_main_at].bag][g_pick[g_main_at].slot]
			.id;
	return 0;
}

/*
 * An item's name, what gear it is (its level and jobs) and its
 * description (tools/items3ds.py's descs.bin), where the talk shows
 */
/*
 * What each spell costs and who learns it (tools/skills3ds.py's
 * spellinfo.bin): records by number, its number and MP (16 bits each),
 * casting time and recast in quarter seconds, element and skill (a byte
 * each), then each job's level (0xFF: never); in "XS3S0002" then who it
 * may target (16 bits), "XS3S0001" not
 */
#define SPELL_JOBS 24
static u8 *g_spell_info;
static size_t g_spell_info_size;

/* a record's bytes: 0 when the file is not one of ours */
static size_t spell_row_size(void)
{
	if (!g_spell_info || g_spell_info_size < 12)
		return 0;
	return !memcmp(g_spell_info, "XS3S0002", 8) ? 34 :
	       !memcmp(g_spell_info, "XS3S0001", 8) ? 32 :
						      0;
}

static const u8 *spell_row(u16 id)
{
	u32 n, lo = 0, hi;
	size_t row = spell_row_size();

	if (!row)
		return NULL;
	memcpy(&n, g_spell_info + 8, 4);
	if (12 + (size_t)n * row > g_spell_info_size)
		return NULL;
	hi = n;
	while (lo < hi) {
		u32 mid = (lo + hi) / 2;
		const u8 *r = g_spell_info + 12 + row * mid;
		u16 number;

		memcpy(&number, r, 2);
		if (number == id)
			return r;
		if (number < id)
			lo = mid + 1;
		else
			hi = mid;
	}
	return NULL;
}

/* 1 when we know spell id, our job or support job has it, and MP enough */
static int may_cast(u16 id)
{
	const u8 *r = spell_row(id);
	const struct xi_stats *s = &g_zone.stats;
	u16 mp;

	if (!r || !bit_of(g_zone.spells, 1024, id))
		return 0;
	memcpy(&mp, r + 2, 2);
	return mp <= s->mp_max &&
	       ((s->job < SPELL_JOBS && r[8 + s->job] <= s->level) ||
		(s->sub_job < SPELL_JOBS && r[8 + s->sub_job] <= s->sub_level));
}

/* who spell id may target (TARGETS_ bits), 0 when it is not known */
static u16 spell_targets(u16 id)
{
	const u8 *r = spell_row_size() == 34 ? spell_row(id) : NULL;
	u16 t = 0;

	if (r)
		memcpy(&t, r + 32, 2);
	return t;
}

/*
 * Each job ability's and pet command's targets and recast timer
 * (tools/skills3ds.py's abilityinfo.bin, "XA3I0001"): records of 6 bytes
 * by the number we use it by, its targets (16 bits), its timer (a byte)
 */
static u8 *g_ability_info;
static size_t g_ability_info_size;

static const u8 *ability_row(u16 id)
{
	u32 n, lo = 0, hi;

	if (!g_ability_info || g_ability_info_size < 12 ||
	    memcmp(g_ability_info, "XA3I0001", 8))
		return NULL;
	memcpy(&n, g_ability_info + 8, 4);
	if (12 + (size_t)n * 6 > g_ability_info_size)
		return NULL;
	hi = n;
	while (lo < hi) {
		u32 mid = (lo + hi) / 2;
		const u8 *r = g_ability_info + 12 + 6 * mid;
		u16 number;

		memcpy(&number, r, 2);
		if (number == id)
			return r;
		if (number < id)
			lo = mid + 1;
		else
			hi = mid;
	}
	return NULL;
}

static u16 ability_targets(u16 id)
{
	const u8 *r = ability_row(id);
	u16 t = 0;

	if (r)
		memcpy(&t, r + 2, 2);
	return t;
}

/* the spell under the Magic list's cursor, or 0 */
static u16 detail_spell(void)
{
	if (g_menu && g_menu_list == DO_MAGIC && g_magic_kind >= 0 &&
	    g_menu_at < g_menu_n)
		return g_menu_ids[g_menu_at];
	return 0;
}

/*
 * Synthesis's window on the top screen, as the game's: the crystal, and
 * the eight slots of what goes in with it, in two rows of four
 */
#define SYNTH_CELL_W 92
#define SYNTH_CELL_H 30
static int synth_window(float y)
{
	const struct xi_item *crystal;
	float x0 = 14;

	if (g_main != MAIN_SYNTH)
		return 0;
	crystal = g_synth_crystal >= 0 ? &g_zone.bag[0][g_synth_crystal] : NULL;
	ui_fill(4, y, 4 + TALK_W, y + TALK_H, HUD_SHADE);
	ui_frame(4, y, TALK_W, TALK_H, 1.0f, 1);
	ui_print(x0, y + 4,
		 crystal && crystal->id ? item_name(crystal->id) :
					  "Choose a crystal",
		 crystal && crystal->id ? UI_GOLD : UI_GREY);
	for (int k = 0; k < SYNTH_MOST; ++k) {
		float x = x0 + (k % 4) * SYNTH_CELL_W;
		float cy = y + 24 + (k / 4) * SYNTH_CELL_H;
		char name[40] = "";

		ui_fill(x, cy, x + SYNTH_CELL_W - 4, cy + SYNTH_CELL_H - 4,
			0x10182890u);
		if (k < g_synth_n)
			snprintf(name, sizeof(name), "%s",
				 item_name(g_zone.bag[0][g_synth_slot[k]].id));
		fit_small(name, sizeof(name), SYNTH_CELL_W - 10);
		ui_print_small(x + 3, cy + 7, name, UI_WHITE);
	}
	return 1;
}

/*
 * The trade's window on the top screen: our offer, and a player's
 * beside it with who has confirmed
 */
static int trade_window(float y)
{
	float half = TALK_W / 2.0f;

	if (!g_menu || g_menu_list != DO_TRADE)
		return 0;
	ui_fill(4, y, 4 + TALK_W, y + TALK_H, HUD_SHADE);
	ui_frame(4, y, TALK_W, TALK_H, 1.0f, 1);
	ui_print_small(14, y + 4, g_we_ok ? "You: confirmed" : "You",
		       g_we_ok ? UI_GOLD : UI_WHITE);
	for (int k = 0; k < g_noffer && k < XI_TRADE_SLOTS; ++k) {
		char row[40];
		int slot = g_offer_slot[k];

		snprintf(row, sizeof(row), "%s x%lu",
			 slot == 0 ? "Gil" : item_name(g_zone.bag[0][slot].id),
			 (unsigned long)g_offer_count[k]);
		fit_small(row, sizeof(row), half - 16);
		ui_print_small(14, y + 18 + k * 12, row, UI_WHITE);
	}
	if (!g_ptrade)
		return 1;
	{
		char who[40];

		snprintf(who, sizeof(who), "%s%s", name_of(g_trade_with),
			 g_they_ok ? ": confirmed" : "");
		fit_small(who, sizeof(who), half - 16);
		ui_print_small(4 + half + 6, y + 4, who,
			       g_they_ok ? UI_GOLD : UI_WHITE);
	}
	for (int k = 0, row_at = 0; k < XI_TRADE_WINDOW; ++k) {
		char row[40];
		u16 item = g_zone.trade_item[1][k];

		if (!item || !g_zone.trade_count[1][k])
			continue;
		snprintf(row, sizeof(row), "%s x%lu",
			 item == 0xFFFF ? "Gil" : item_name(item),
			 (unsigned long)g_zone.trade_count[1][k]);
		fit_small(row, sizeof(row), half - 16);
		ui_print_small(4 + half + 6, y + 18 + row_at++ * 12, row,
			       UI_WHITE);
	}
	return 1;
}

/* a spell's name, cost, times, element, who learns it and description */
static int spell_window(u16 id, float y)
{
	static const char *const element[] = {
		"Fire",	   "Ice",   "Wind",  "Earth",
		"Thunder", "Water", "Light", "Dark",
	};
	const u8 *r = id ? spell_row(id) : NULL;
	const char *desc = name_in(&g_spell_descs, id);
	char text[512];
	int at = 0;

	if (!id)
		return 0;
	if (r) {
		u16 mp;

		memcpy(&mp, r + 2, 2);
		at = snprintf(text, sizeof(text),
			      "MP %u  Cast %.1fs  Recast %.1fs%s%s", mp,
			      r[4] / 4.0f, r[5] / 4.0f, r[6] < 8 ? "  " : "",
			      r[6] < 8 ? element[r[6]] : "");
		if (spell_wait(id))
			at += snprintf(text + at, sizeof(text) - at,
				       "  Next %.0fs",
				       spell_wait(id) / 1000.0f);
		at += snprintf(text + at, sizeof(text) - at, "\n");
		for (int j = 1; j < SPELL_JOBS && at < (int)sizeof(text) - 12;
		     ++j)
			if (r[8 + j] != 0xFF)
				at += snprintf(text + at, sizeof(text) - at,
					       "%s%u ", job_name((u8)j),
					       r[8 + j]);
		if (at < (int)sizeof(text) - 2)
			text[at++] = '\n';
	}
	snprintf(text + at, sizeof(text) - at, "%s",
		 strcmp(desc, "?") ? desc : "");
	wrap_talk(text, TALK_W - 20);
	ui_fill(4, y, 4 + TALK_W, y + TALK_H, HUD_SHADE);
	ui_frame(4, y, TALK_W, TALK_H, 1.0f, 1);
	ui_print(14, y + 4, name_in(&g_spell_names, id), UI_GOLD);
	for (int k = 0; k < TALK_LINES && k < g_nwrapped; ++k)
		ui_print(14, y + 20 + k * TALK_LINE_H, g_wrapped[k], UI_WHITE);
	return 1;
}

/*
 * The ability or weapon skill under the list's cursor, by its number in
 * abilities.bin (512 and a job ability's), or 0
 */
static int detail_ability(void)
{
	if (!g_menu || g_menu_at >= g_menu_n)
		return 0;
	if (g_menu_list == DO_ABILITY && g_magic_kind >= 0)
		return ability_names_at[g_magic_kind] + g_menu_ids[g_menu_at];
	if (g_menu_list == DO_SKILL)
		return g_menu_ids[g_menu_at];
	return 0;
}

static int ability_window(int key, float y)
{
	const char *desc = name_in(&g_ability_descs, (u16)key);

	if (!key)
		return 0;
	wrap_talk(strcmp(desc, "?") ? desc : "", TALK_W - 20);
	ui_fill(4, y, 4 + TALK_W, y + TALK_H, HUD_SHADE);
	ui_frame(4, y, TALK_W, TALK_H, 1.0f, 1);
	ui_print(14, y + 4, name_in(&g_ability_names, (u16)key), UI_GOLD);
	for (int k = 0; k < TALK_LINES && k < g_nwrapped; ++k)
		ui_print(14, y + 20 + k * TALK_LINE_H, g_wrapped[k], UI_WHITE);
	return 1;
}

/*
 * A piece of gear's kind and races as the game's details give them:
 * "(Club) All Races", a weapon by its skill, armour by its slot
 */
static const char *kind_line(u16 id)
{
	static const char *const skill[] = {
		"",	     "Hand-to-Hand", "Dagger",
		"Sword",     "Great Sword",  "Axe",
		"Great Axe", "Scythe",	     "Polearm",
		"Katana",    "Great Katana", "Club",
		"Staff",
	};
	static const char *const slot[16] = {
		"Main",	   "Sub",  "Ranged", "Ammo", "Head",  "Body",
		"Hands",   "Legs", "Feet",   "Neck", "Waist", "Earring",
		"Earring", "Ring", "Ring",   "Back",
	};
	static const char *const race[9] = {
		"",	  "Hume M", "Hume F", "Elvaan M", "Elvaan F",
		"Taru M", "Taru F", "Mithra", "Galka",
	};
	static char line[96];
	u16 races, level;
	u32 jobs;
	u8 sk;
	u16 slots = gear_slots(id, &races, &level, &jobs);
	int at, k = 0;

	line[0] = 0;
	if (!slots)
		return line;
	item_flags(id, &sk);
	while (k < 15 && !(slots >> k & 1))
		++k;
	at = snprintf(line, sizeof(line), "(%s) ",
		      sk && sk < ARRAY_SIZE(skill) ? skill[sk] :
		      sk == 25			   ? "Archery" :
		      sk == 26			   ? "Marksmanship" :
		      sk == 27			   ? "Throwing" :
						     slot[k]);
	if (!races || (races & 0x1FE) == 0x1FE) {
		snprintf(line + at, sizeof(line) - at, "All Races");
		return line;
	}
	for (int r = 1; r <= 8 && at < (int)sizeof(line) - 12; ++r)
		if (races >> r & 1)
			at += snprintf(line + at, sizeof(line) - at, "%s ",
				       race[r]);
	return line;
}

/* Rare and Ex, ending at x, as the game marks them */
static void badges(u16 id, float x, float y)
{
	u8 sk;
	u16 flags = item_flags(id, &sk);

	if (flags & 0x4000)
		x -= ui_print_small(x - ui_small_width("Ex"), y, "Ex",
				    UI_GOLD) +
		     6;
	if (flags & 0x8000)
		ui_print_small(x - ui_small_width("Rare"), y, "Rare", UI_GOLD);
}

static int item_window(u16 id, float y)
{
	char text[512], jobs[160] = "";
	const char *desc;
	u16 races, level;
	u32 job_bits;

	if (!id || id == 0xFFFF)
		return 0;
	desc = far_name(&g_item_descs, id);
	if (gear_slots(id, &races, &level, &job_bits)) {
		int all = 1, at;

		for (int j = 1; j < 23; ++j)
			all &= (job_bits >> j) & 1;
		at = snprintf(jobs, sizeof(jobs), "Lv.%u ", level);
		for (int j = 1; j < 23 && !all && at < (int)sizeof(jobs) - 5;
		     ++j)
			if ((job_bits >> j) & 1)
				at += snprintf(jobs + at, sizeof(jobs) - at,
					       "%s ", job_name((u8)j));
		if (all)
			snprintf(jobs + at, sizeof(jobs) - at, "All Jobs");
	}
	snprintf(text, sizeof(text), "%s%s%s%s%s", kind_line(id),
		 kind_line(id)[0] ? "\n" : "", jobs, jobs[0] ? "\n" : "",
		 strcmp(desc, "?") ? desc : "");
	wrap_talk(text, TALK_W - 20);
	ui_fill(4, y, 4 + TALK_W, y + TALK_H, HUD_SHADE);
	ui_frame(4, y, TALK_W, TALK_H, 1.0f, 1);
	item_icon(id, 14, y + 4);
	ui_print(14 + ICON_PX + 4, y + 4, item_name(id), UI_GOLD);
	badges(id, 4 + TALK_W - 10, y + 5);
	for (int k = 0; k < TALK_LINES && k < g_nwrapped; ++k)
		ui_print(14, y + 20 + k * TALK_LINE_H, g_wrapped[k], UI_WHITE);
	return 1;
}

/* the merit under the Merits page's cursor: its name and description */
static int merit_window(const struct xi_merit *e, float y)
{
	char text[512];

	if (!e)
		return 0;
	snprintf(text, sizeof(text), "%s",
		 name_in(&g_merit_names, (u16)(e->id + 1)));
	wrap_talk(text, TALK_W - 20);
	ui_fill(4, y, 4 + TALK_W, y + TALK_H, HUD_SHADE);
	ui_frame(4, y, TALK_W, TALK_H, 1.0f, 1);
	ui_print(14, y + 4, name_in(&g_merit_names, e->id), UI_GOLD);
	for (int k = 0; k < TALK_LINES && k < g_nwrapped; ++k)
		ui_print(14, y + 20 + k * TALK_LINE_H, g_wrapped[k], UI_WHITE);
	return 1;
}

/* the job point under the cursor: its name and description */
static int jp_window(const struct xi_job_point *p, float y)
{
	char text[512];

	if (!p)
		return 0;
	snprintf(text, sizeof(text), "%s",
		 name_in(&g_jp_names, (u16)(2 * p->id + 1)));
	wrap_talk(text, TALK_W - 20);
	ui_fill(4, y, 4 + TALK_W, y + TALK_H, HUD_SHADE);
	ui_frame(4, y, TALK_W, TALK_H, 1.0f, 1);
	ui_print(14, y + 4, name_in(&g_jp_names, (u16)(2 * p->id)), UI_GOLD);
	for (int k = 0; k < TALK_LINES && k < g_nwrapped; ++k)
		ui_print(14, y + 20 + k * TALK_LINE_H, g_wrapped[k], UI_WHITE);
	return 1;
}

/* the lost connection's box, over the top screen */
static void lost_window(void)
{
	char text[256];
	float y = UI_H / 2 - TALK_H / 2;

	if (g_signing)
		snprintf(text, sizeof(text), "%s\nSigning in again...",
			 g_lost_why);
	else if (g_retry_at)
		snprintf(text, sizeof(text),
			 "%s\nTrying again in %d s (%d of %d).\n"
			 "A: now  B: stay offline  X: sign-in menu",
			 g_lost_why,
			 (int)((g_retry_at - osGetTime() + 999) / 1000),
			 g_retries + 1, RETRIES);
	else
		snprintf(text, sizeof(text),
			 "%s\nA: sign in again  B: stay offline\n"
			 "X: sign-in menu",
			 g_lost_why);
	wrap_talk(text, TALK_W - 20);
	ui_fill(4, y, 4 + TALK_W, y + TALK_H, HUD_SHADE);
	ui_frame(4, y, TALK_W, TALK_H, 1.0f, 1);
	ui_print(14, y + 4, "Connection lost", UI_GOLD);
	for (int k = 0; k < TALK_LINES && k < g_nwrapped; ++k)
		ui_print(14, y + 20 + k * TALK_LINE_H, g_wrapped[k], UI_WHITE);
}

/*
 * The game's compass and radar at the foot of the left, over the line of
 * Vana'diel's time and the square we are in ("12:17 (I-8)", after the
 * day's element), as the game has them over its log. The compass is its
 * sheet "compass", laid flat as the game's, wider than it is tall: the
 * dial (one quarter, mirrored) and N, E, W and S
 * (news's quarters, in that order) where they lie from the camera, N
 * red. Within RADAR_RANGE the radar dots who is about: the party purple,
 * other players blue, NPCs green, and monsters red to the jobs that see
 * them (BST, BLU, NIN, RNG, SMN, THF, main or support).
 */
#define RADAR_RANGE 20.0f
#define COMPASS_RX 34.0f
#define COMPASS_RY 20.0f

static int sees_monsters(int job)
{
	return job == 6 || job == 9 || job == 11 || job == 13 || job == 15 ||
	       job == 16;
}

/* the radar's dots round the compass's middle; s, c the camera's turn */
static void radar(float cx, float cy, float s, float c)
{
	int monsters = sees_monsters(g_zone.stats.job) ||
		       sees_monsters(g_zone.stats.sub_job);

	for (int i = 0; i < XI_ENTITIES; ++i) {
		const struct xi_entity *e = &g_zone.entity[i];
		float dx = e->pos[0] - g_me[0], dz = e->pos[2] - g_me[2];
		float kx = (COMPASS_RX - 4) / RADAR_RANGE;
		float ky = (COMPASS_RY - 4) / RADAR_RANGE, x, up;
		u32 rgba;

		if (!e->seen || e->hidden || e->kind == XI_NONE ||
		    i == g_zone.self_index ||
		    dx * dx + dz * dz > RADAR_RANGE * RADAR_RANGE)
			continue;
		rgba = in_party(i)  ? 0xC070FFFFu :
		       e->is_player ? 0x50A0FFFFu :
		       !e->monster  ? 0x50E050FFu :
		       monsters	    ? 0xFF4040FFu :
				      0;
		if (!rgba)
			continue;
		x = dx * c - dz * s;
		up = dx * s + dz * c;
		ui_fill(cx + x * kx - 1.5f, cy - up * ky - 1.5f,
			cx + x * kx + 1.5f, cy - up * ky + 1.5f, rgba);
	}
}

/* the way's next turn as a mark on the compass's rim, and one inside */
static void way_on_compass(float cx, float cy, float s, float c)
{
	static int logged;
	float dx = g_way_head[0] - g_me[0], dz = g_way_head[1] - g_me[2];
	float d = sqrtf(dx * dx + dz * dz), x, up;

	if (!g_nway || !g_way_head_ok)
		return;
	/*
	 * a point that is not a number would draw quads that are not
	 * either; the HOME Menu crashed taking the GPU while this mark drew
	 */
	if (!isfinite(d) || !isfinite(s) || !isfinite(c)) {
		if (!logged)
			log_line(
				"compass: the way's point is not a number (%f %f, us %f %f)\n",
				g_way_head[0], g_way_head[1], g_me[0], g_me[2]);
		logged = 1;
		return;
	}
	if (d < 1.0f)
		return;
	dx /= d;
	dz /= d;
	x = dx * c - dz * s;
	up = dx * s + dz * c;
	for (int k = 0; k < 2; ++k) {
		float r = k ? 3.0f : 2.0f, in = k ? 3.0f : 10.0f;
		float px = cx + x * (COMPASS_RX - in),
		      py = cy - up * (COMPASS_RY - in * 0.6f);

		ui_fill(px - r - 1, py - r - 1, px + r + 1, py + r + 1,
			0x000000FFu);
		ui_fill(px - r, py - r, px + r, py + r, WAY_COLOUR);
	}
}

/*
 * The weather after the time: its element's icon and its name, as the
 * game's (0x057). Elements' weathers come two a element, the second
 * stronger, in fire, water, earth, wind, ice, thunder, light, dark's
 * order; the icons are the days', in fire, earth, water, wind, ice,
 * thunder, light, dark's.
 */
static void weather_draw(float x, float y)
{
	static const char *const name[] = {
		"",	      "Sunshine",      "Clouds",  "Fog",
		"Hot Spell",  "Heat Wave",     "Rain",	  "Squall",
		"Dust Storm", "Sand Storm",    "Wind",	  "Gales",
		"Snow",	      "Blizzards",     "Thunder", "Thunderstorms",
		"Auroras",    "Stellar Glare", "Gloom",	  "Darkness",
	};
	static const char *const icon[8] = { "elfire", "elwater", "elearth",
					     "elwind", "elice",	  "elthunde",
					     "elholy", "eldark" };
	u16 w = g_zone.weather;

	if (!w || w >= ARRAY_SIZE(name))
		return;
	if (w >= 4) {
		ui_image(x, y + 1, x + 11, y + 12, icon[(w - 4) / 2], 0, 0, 16,
			 16);
		x += 13;
	}
	ui_print_small(x, y, name[w], UI_WHITE);
}

static void compass(void)
{
	static const char *const element[8] = { "elfire", "elearth", "elwater",
						"elwind", "elice",   "elthunde",
						"elholy", "eldark" };
	static const struct {
		float u, v, dx, dz;
		u32 rgba;
	} letter[4] = {
		{ 0, 0, 0, 1, 0xFF8080FFu },
		{ 16, 0, 1, 0, 0xC0C0C0FFu },
		{ 0, 16, -1, 0, 0xC0C0C0FFu },
		{ 16, 16, 0, -1, 0xC0C0C0FFu },
	};
	float y = UI_H - 17, cx = 4 + COMPASS_RX, cy = y - 2 - COMPASS_RY;
	float s = sinf(g_yaw), c = cosf(g_yaw);
	char square[16], line[32];
	u64 minutes;

	ui_image(cx - COMPASS_RX, cy - COMPASS_RY, cx, cy, "compass", 0, 0, 32,
		 32);
	ui_image(cx, cy - COMPASS_RY, cx + COMPASS_RX, cy, "compass", 32, 0, 0,
		 32);
	ui_image(cx - COMPASS_RX, cy, cx, cy + COMPASS_RY, "compass", 0, 32, 32,
		 0);
	ui_image(cx, cy, cx + COMPASS_RX, cy + COMPASS_RY, "compass", 32, 32, 0,
		 0);
	for (int k = 0; k < 4; ++k) {
		/* across the screen and up it, from where the camera looks */
		float x = letter[k].dx * c - letter[k].dz * s;
		float up = letter[k].dx * s + letter[k].dz * c;
		float px = cx + x * (COMPASS_RX - 9),
		      py = cy - up * (COMPASS_RY - 7);

		ui_image_tint(px - 6, py - 6, px + 6, py + 6, "news",
			      letter[k].u, letter[k].v, letter[k].u + 16,
			      letter[k].v + 16, letter[k].rgba);
	}
	radar(cx, cy, s, c);
	way_on_compass(cx, cy, s, c);
	ui_image(cx - 3, cy - 3, cx + 3, cy + 3, "marker", 48, 21, 54, 27);
	if (!g_zone.vana_ms)
		return;
	minutes = (u64)(vana_now() * 25.0 / 60.0);
	if (!our_square(square, sizeof(square)))
		square[0] = 0;
	snprintf(line, sizeof(line), "%02u:%02u %s",
		 (unsigned int)(minutes % 1440 / 60),
		 (unsigned int)(minutes % 60), square);
	ui_image(4, y + 1, 15, y + 12, element[minutes / 1440 % 8], 0, 0, 16,
		 16);
	ui_print_small(17, y, line, UI_WHITE);
	weather_draw(17 + ui_small_width(line) + 6, y);
}

/*
 * Our status effects' icons along the top of the right, from its edge in
 * the order the server lists them, as the game's, with no timers (it has none):
 * tools/status3ds.py's status_icons.bin, one grid of every effect's.
 * Where they end, for the casting bar under them.
 */
#define EFFECT_ICON 14.0f
#define EFFECTS_A_ROW 9 /* clear of the pinned entries at the left */
static C3D_Tex g_effect_tex;
static u32 g_effect_icon, g_effect_grid, g_neffect_icons;

static void load_effect_icons(const char *path)
{
	size_t size = 0;
	u8 *f = read_all(path, &size, 0);
	u32 h[7];

	if (!f || size < 36 || memcmp(f, "XS3C0001", 8))
		goto done;
	memcpy(h, f + 8, sizeof(h));
	if (36 + (size_t)h[6] > size ||
	    !C3D_TexInit(&g_effect_tex, h[4], h[5],
			 h[3] ? GPU_RGBA4 : GPU_RGB565))
		goto done;
	memcpy(g_effect_tex.data, f + 36,
	       h[6] < g_effect_tex.size ? h[6] : g_effect_tex.size);
	C3D_TexFlush(&g_effect_tex);
	C3D_TexSetFilter(&g_effect_tex, GPU_LINEAR, GPU_LINEAR);
	ui_texture("effects", &g_effect_tex, h[4], h[5]);
	g_neffect_icons = h[0];
	g_effect_icon = h[1];
	g_effect_grid = h[2];
done:
	free(f);
}

/* status effect e's icon, size square, its top left at x, y */
static void status_icon(u16 e, float x, float y, float size)
{
	float u, v;

	if (!g_effect_grid || !e || e >= g_neffect_icons)
		return;
	u = (float)(e % g_effect_grid * g_effect_icon);
	v = (float)(e / g_effect_grid * g_effect_icon);
	ui_image(x, y, x + size, y + size, "effects", u, v, u + g_effect_icon,
		 v + g_effect_icon);
}

/* effect e's icon at x, y, from the right; 0 when it has none */
static int effect_icon(u16 e, float x, float y)
{
	float u, v;

	/* 0x0FF none; 0, KO, is shown as being dead instead */
	if (!g_effect_grid || e == 0x0FF || !e || e >= g_neffect_icons)
		return 0;
	u = (float)(e % g_effect_grid * g_effect_icon);
	v = (float)(e / g_effect_grid * g_effect_icon);
	ui_image(x, y, x + EFFECT_ICON, y + EFFECT_ICON, "effects", u, v,
		 u + g_effect_icon, v + g_effect_icon);
	return 1;
}

/*
 * The seconds left on our effect e (0x063 kind 9), or -1 for no end.
 * used marks the ends taken, for two of one effect.
 */
static int effect_left(u16 e, u32 *used)
{
	u64 now = osGetTime();

	for (int j = 0; j < XI_EFFECTS; ++j) {
		if (g_zone.effect_icon[j] != e || *used & 1u << j)
			continue;
		*used |= 1u << j;
		if (!g_zone.effect_end[j])
			return -1;
		return g_zone.effect_end[j] > now ?
			       (int)((g_zone.effect_end[j] - now + 999) /
				     1000) :
			       0;
	}
	return -1;
}

/*
 * Our effects' icons, at the top right; the last minute of one counts
 * down over its foot, as an effect about to wear off
 */
static float effect_icons(void)
{
	float y = 4;
	int n = 0;
	u32 used = 0;

	for (int i = 0; i < XI_EFFECTS; ++i) {
		u16 e = g_zone.effects[i];
		float x = UI_TOP_W - 4 - EFFECT_ICON -
			  n % EFFECTS_A_ROW * (EFFECT_ICON + 1);
		float at = 4 + n / EFFECTS_A_ROW * (EFFECT_ICON + 1);
		int left;
		char s[4];

		if (!effect_icon(e, x, at))
			continue;
		y = at;
		left = effect_left(e, &used);
		if (left >= 0 && left < 60) {
			snprintf(s, sizeof(s), "%d", left);
			ui_print_small(x + EFFECT_ICON - ui_small_width(s),
				       y + EFFECT_ICON - 9, s, UI_WHITE);
		}
		++n;
	}
	return n ? y + EFFECT_ICON + 4 : 4;
}

/*
 * A party member's effects (0x076), when one is targeted: a row of their
 * icons over the target window, its right edge at right
 */
static void target_effects(float right, float y)
{
	const struct xi_member *p = NULL;
	int n = 0;

	if (g_target < 0 || g_target == g_zone.self_index ||
	    !in_party(g_target))
		return;
	for (int k = 0; k < g_zone.nmembers && !p; ++k)
		if (g_zone.member[k].id == g_zone.entity[g_target].id)
			p = &g_zone.member[k];
	for (int i = 0; p && i < XI_MEMBER_EFFECTS && n < EFFECTS_A_ROW; ++i)
		n += effect_icon(p->effects[i],
				 right - EFFECT_ICON - n * (EFFECT_ICON + 1),
				 y - EFFECT_ICON - 2);
}

/*
 * The game's "Casting Time": a window at the top of the right whose bar
 * fills over the spell's own casting time (spellinfo.bin), from our
 * start (0x028 category 8) till it is cast or stopped (cast_begun())
 */
#define CAST_X (UI_TOP_W - 4 - 120)

static void cast_bar(float y)
{
	u32 gone = (u32)(osGetTime() - g_cast_from);
	int pct;
	char v[8];

	if (!g_cast_from || !g_cast_ms)
		return;
	if (gone > g_cast_ms + 500) {
		g_cast_from = 0;
		return;
	}
	pct = gone >= g_cast_ms ? 100 : (int)(gone * 100 / g_cast_ms);
	ui_fill(CAST_X + 2, y + 2, CAST_X + 120 - 2, y + 30 - 2, HUD_SHADE);
	ui_frame(CAST_X, y, 120, 30, 1.0f, 0);
	ui_print_small(CAST_X + 6, y + 3, "Casting Time", UI_WHITE);
	snprintf(v, sizeof(v), "%d%%", pct);
	ui_print_small(CAST_X + 120 - 6 - ui_small_width(v), y + 3, v,
		       UI_WHITE);
	gauge(CAST_X + 6, y + 19, 120 - 12, 4, pct, 100, 0xE8C060FFu);
}

/*
 * The alliance's other two parties on the top screen as cards. The first
 * is a column on the left under the pins. The second goes under it when
 * the two have 9 or fewer, else on the right under our status icons and
 * over the target window, its cards with no room there under the first. The
 * right keeps the icons' first row, and starts level with the left
 * under pins. A card is a member's name with HP and MP bars, lit when
 * targeted and dimmed out of sight. The hotbars are drawn after, over
 * them while held.
 */
#define AC_W 74
#define AC_H 15
/* under the status icons' first row */
#define AC_RIGHT_TOP (4 + EFFECT_ICON + 4)

/* two parties of this many in all are both on the left */
#define AC_LEFT_MOST 9
/* the left column's floor: over the compass */
#define AC_LEFT_BOTTOM (UI_H - 17 - 2 - 2 * COMPASS_RY - 6)

/*
 * Up to count of a party's cards, from its member first, down from y:
 * how many were drawn
 */
static int alliance_column(int party, int first, int count, float x, float y)
{
	int k = 0, drawn = 0;

	for (int i = 0; i < g_zone.nmembers && drawn < count; ++i) {
		const struct xi_member *p = &g_zone.member[i];
		int at = member_at(p);
		int lit = at >= 0 && at == g_target;
		char name[20];

		if (p->party != party || k++ < first)
			continue;
		++drawn;
		ui_fill(x, y, x + AC_W, y + AC_H, lit ? LIT : CARD_SHADE);
		snprintf(name, sizeof(name), "%s", p->name);
		fit_small(name, sizeof(name), AC_W - 6);
		ui_print_small(x + 3, y, name,
			       lit    ? UI_GOLD :
			       at < 0 ? UI_GREY :
					ALLIANCE_COLOUR);
		gauge(x + 3, y + AC_H - 4, 44, 2, p->hpp, 100, HP_COLOUR);
		gauge(x + 50, y + AC_H - 4, AC_W - 53, 2, p->mpp, 100,
		      MP_COLOUR);
		y += AC_H + 1;
	}
	return drawn;
}

/* how many cards fit from top to bottom */
static int cards_fit(float top, float bottom)
{
	return top < bottom ? (int)((bottom - top + 1) / (AC_H + 1)) : 0;
}

static void alliance_cards(float icons_end)
{
	int ours = our_party(), count[3] = { 0 }, party[2], n = 0, right, left;
	float bottom = HUD_Y - TARGET_H - EFFECT_ICON - 8, under;
	float left_top = g_pins_end > 4.0f ? fmaxf(g_pins_end, AC_RIGHT_TOP) :
					     4.0f;
	float right_top = fmaxf(fmaxf(icons_end, AC_RIGHT_TOP), left_top);

	for (int i = 0; i < g_zone.nmembers; ++i)
		if (g_zone.member[i].party < 3)
			++count[g_zone.member[i].party];
	for (int k = 0; k < 3 && n < 2; ++k)
		if (k != ours && count[k])
			party[n++] = k;
	if (!n)
		return;
	alliance_column(party[0], 0, count[party[0]], 4, left_top);
	if (n < 2)
		return;
	/*
	 * under the first party when the two have AC_LEFT_MOST or fewer;
	 * else on the right, what has no room there under the first;
	 * beside the first only when neither has room
	 */
	under = left_top + count[party[0]] * (AC_H + 1) + 4;
	right = cards_fit(right_top, bottom);
	left = cards_fit(under, AC_LEFT_BOTTOM);
	if (count[party[0]] + count[party[1]] <= AC_LEFT_MOST &&
	    count[party[1]] <= left) {
		alliance_column(party[1], 0, left, 4, under);
	} else if (count[party[1]] <= right + left) {
		alliance_column(party[1], 0, right, UI_TOP_W - 4 - AC_W,
				right_top);
		alliance_column(party[1], right, left, 4, under);
	} else {
		alliance_column(party[1], 0, count[party[1]], 4 + AC_W + 3,
				left_top);
	}
}

static void hud(void)
{
	const struct xi_stats *s = &g_zone.stats;
	float x = HUD_X, y = HUD_Y, w, icons_end;
	char name[24], v[24];

	ui_screen(UI_TOP);
	ui_clear();
	fade_draw();
	if (!g_in_cutscene && !ev_hud_hidden()) {
		tag_cursors();
		chr_pins_draw();
	}
	/* an event's item (0x93) shows over its talk */
	if (talk_window()) {
		item_window((u16)ev_item(), 4);
		ui_screen(UI_BOTTOM);
		return;
	}
	if (g_in_cutscene || ev_hud_hidden()) {
		ui_screen(UI_BOTTOM);
		return;
	}
	if (trade_window(UI_H - TALK_H - 4) ||
	    synth_window(UI_H - TALK_H - 4) ||
	    item_window(detail_item(), UI_H - TALK_H - 4) ||
	    spell_window(detail_spell(), UI_H - TALK_H - 4) ||
	    ability_window(detail_ability(), UI_H - TALK_H - 4) ||
	    merit_window(merit_at(), UI_H - TALK_H - 4) ||
	    jp_window(jp_at(), UI_H - TALK_H - 4)) {
		ui_screen(UI_BOTTOM);
		return;
	}
	compass();
	icons_end = effect_icons();
	alliance_cards(icons_end);
	cast_bar(icons_end);
	crossbar();
	rbar();
	fish_draw();
	field_timer();
	field_extra();
	track_draw();
	if (g_st_open)
		subtarget_draw();
	hud_window(x, y, HUD_H, 0);
	pet_window(x - HUD_W - 3, y);
	snprintf(v, sizeof(v), "%ld", our_hp());
	ui_print_small(x + 35 - ui_small_width(v), y + 4, v, UI_WHITE);
	gauge(x + 5, y + 17, 30, 3, our_hp(), s->hp_max, HP_COLOUR);
	if (s->mp_max) {
		snprintf(v, sizeof(v), "%lu", (unsigned long)g_zone.mp);
		ui_print_small(x + 61 - ui_small_width(v), y + 4, v, UI_WHITE);
	}
	gauge(x + 39, y + 17, 22, 3, (long)g_zone.mp, s->mp_max, MP_COLOUR);
	snprintf(v, sizeof(v), "%lu", (unsigned long)g_zone.tp);
	ui_print_small(x + 91 - ui_small_width(v), y + 4, v,
		       g_zone.tp >= 1000 ? TP_COLOUR : UI_WHITE);
	gauge(x + 65, y + 17, 26, 3, (long)g_zone.tp, TP_MOST, TP_COLOUR);

	if (g_target >= 0) {
		const struct xi_entity *t = &g_zone.entity[g_target];

		y -= TARGET_H + 3;
		hud_window(x, y, TARGET_H, g_engaged);
		target_effects(x + 96, y);
		/* the Mog House door has no HP to show */
		v[0] = 0;
		if (g_target != MH_DOOR)
			snprintf(v, sizeof(v), "%u%%", t->hpp);
		w = ui_small_width(v);
		ui_print_small(x + 91 - w, y + 3, v, UI_WHITE);
		snprintf(name, sizeof(name), "%s", shown_name(t));
		fit_small(name, sizeof(name), 82 - w);
		ui_print_small(x + 5, y + 3, name, name_colour(g_target));
		if (g_target != MH_DOOR)
			gauge(x + 5, y + 16, 86, 3, t->hpp, 100, HP_COLOUR);
	}
	ui_screen(UI_BOTTOM);
}

/*
 * The title screen: the profiles (session.h), each a server and a
 * sign-in. A signs in with a profile and opens its menu: the account's
 * characters, making one, and deleting one. On the characters A enters,
 * Y makes the character the profile's own. On the profiles Y types a
 * profile's versions in, X twice forgets one. It ends signed in (1),
 * offline (0), or with START to quit (-1).
 */
enum {
	TITLE_PROFILES,
	TITLE_CHARS,
	TITLE_MENU,
	TITLE_CREATE,
	TITLE_XCHARS, /* a character, for its squad */
	TITLE_SQUAD,
	TITLE_MATE,
	TITLE_MATE_NEW,
	TITLE_HARDCORE,
	TITLE_VISIT,
	TITLE_SERVER, /* the offline server's settings */
	TITLE_GM,
	TITLE_UPDATE,
};
static int g_title_page, g_title_at, g_title_top;
/*
 * XI: Forever Offline's theme, the music the sign-in pages play once its
 * service answers: tools/setup_3ds.py --theme puts it in the data set
 */
#define XIFO_THEME 900
/* ui.pak's image of the game's logo (tools/ui3ds.py) */
#define TITLE_LOGO "xilogo"
static int g_forget = -1; /* the profile X asked to forget, once more */
static char g_title_said[300];
static char g_title_next[64]; /* good news for after the next sign-in */
static int g_title_good; /* what was said is good news, not a failure */
static int g_title_deleting; /* the characters page deletes on A */
static int g_title_doomed = -1; /* the character A asked to delete, again */

/*
 * From Squad on only on XI: Forever Offline (g_xifo), and GM level only
 * when its service has it (g_xifo_gm). A visit's profile (g_xifo_away)
 * has Come home in Squad's place instead.
 */
static const char *const g_title_menu[] = {
	"Characters", "Create character",   "Delete a character",
	"Squad",      "Hardcore character", "Visit a world",
	"GM level",
};
#define MENU_HOME 3
#define MENU_GM 6
static int g_xifo_gm;
#define GM_MOST 5 /* the highest a server command asks for */
static int g_home_force; /* Come home asked again without held things */

/* the character being made, as the game first offers it */
static struct xi_new_character g_new = { .race = 1,
					 .size = 1,
					 .job = 1,
					 .nation = 1 };

enum { NEW_NAME, NEW_RACE, NEW_FACE, NEW_SIZE, NEW_JOB, NEW_NATION, NEW_GO };

static const char *const g_new_race[] = {
	"Hume male",	 "Hume female",	    "Elvaan male", "Elvaan female",
	"Tarutaru male", "Tarutaru female", "Mithra",	   "Galka",
};
static const char *const g_new_size[] = { "Small", "Medium", "Large" };
static const char *const g_new_job[] = {
	"Warrior", "Monk", "White Mage", "Black Mage", "Red Mage", "Thief",
};
static const char *const g_new_nation[] = { "San d'Oria", "Bastok",
					    "Windurst" };

static void new_row(int k, struct row *r)
{
	static const char *const what[] = { "Name", "Race", "Face",
					    "Size", "Job",  "Nation" };

	if (k == NEW_GO) {
		snprintf(r->left, sizeof(r->left), "Create this character");
		r->colour = UI_GOLD;
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s", what[k]);
	switch (k) {
	case NEW_NAME:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_new.name[0] ? g_new.name : "(A: type it)");
		break;
	case NEW_RACE:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_new_race[g_new.race - 1]);
		break;
	case NEW_FACE:
		snprintf(r->right, sizeof(r->right), "%d%c", g_new.face + 1,
			 'A' + g_new.hair);
		break;
	case NEW_SIZE:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_new_size[g_new.size]);
		break;
	case NEW_JOB:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_new_job[g_new.job - 1]);
		break;
	default:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_new_nation[g_new.nation]);
		break;
	}
}

/* Left and Right on the creation page: the row's choice, wrapping */
static void new_change(int k, int step)
{
	int face = g_new.face * 2 + g_new.hair;

	switch (k) {
	case NEW_RACE:
		g_new.race = (u8)((g_new.race - 1 + 8 + step) % 8 + 1);
		break;
	case NEW_FACE:
		face = (face + 16 + step) % 16;
		g_new.face = (u8)(face / 2);
		g_new.hair = (u8)(face % 2);
		break;
	case NEW_SIZE:
		g_new.size = (u8)((g_new.size + 3 + step) % 3);
		break;
	case NEW_JOB:
		g_new.job = (u8)((g_new.job - 1 + 6 + step) % 6 + 1);
		break;
	case NEW_NATION:
		g_new.nation = (u8)((g_new.nation + 3 + step) % 3);
		break;
	default:
		break;
	}
}

/*
 * A name typed over out, as the game takes it: 3 to 15 letters, the
 * first capital and the rest small. 0, with a reason said, when it is not.
 */
static int type_name(char *out, size_t size)
{
	char name[16];
	size_t n;

	snprintf(name, sizeof(name), "%s", out);
	if (!type_text("Name: 3 to 15 letters", name, sizeof(name)))
		return 0;
	n = strlen(name);
	for (size_t i = 0; i < n; ++i)
		if (!isalpha((unsigned char)name[i])) {
			snprintf(g_title_said, sizeof(g_title_said),
				 "A name is letters only.");
			return 0;
		}
	if (n < 3) {
		snprintf(g_title_said, sizeof(g_title_said),
			 "A name is 3 to 15 letters.");
		return 0;
	}
	for (size_t i = 0; i < n; ++i)
		name[i] = (char)(i ? tolower((unsigned char)name[i]) :
				     toupper((unsigned char)name[i]));
	snprintf(out, size, "%s", name);
	return 1;
}

/*
 * XI: Forever Offline's pages at sign-in, when the profile's server runs
 * its service (xifo.h): a character's squad, and Hardcore characters.
 * The service does the work with the kit launcher's own rules and words,
 * and refuses squad changes while the character plays.
 */
static char g_xreply[4096];

struct xchar {
	int id, mode, pending, gm;
	char name[16];
};
static struct xchar g_xchars[16];
static int g_nxchars, g_xchar;

static struct mate g_mates[MATES], g_mate;
static int g_nmates, g_mates_most, g_mate_level_top, g_squad_online;
static u32 g_jobs_open; /* a bit for each job the character's mates may take */
static int g_mate_doomed = -1; /* the row A asked to do for good, again */

/* by the server's [HC]Mode: 5 is not a mode, 6 is Era */
static const char *const g_hc_modes[] = { "",	    "Iron",	  "Steel",
					  "Silver", "Randomized", "",
					  "Era" };
#define HC_ERA 6

enum {
	MATE_MJOB,
	MATE_SJOB,
	MATE_ROLE,
	MATE_MODE,
	MATE_SAVE,
	MATE_RACE,
	MATE_FACE,
	MATE_LOOK,
	MATE_RENAME,
	MATE_DELETE,
	MATE_ROWS
};
enum { NM_NAME, NM_JOB, NM_LEVEL, NM_GO, NM_ROWS };
static char g_nm_name[16];
static int g_nm_job = 1, g_nm_level = 1;

enum { HC_MODE, HC_NAME, HC_PERMA, HC_GO, HC_LIST };
struct hc_char {
	char name[16], mode[12], job[4], survived[16];
	int level, dead;
};
static struct hc_char g_hcs[16];
static int g_nhcs, g_hc_mode = 1, g_hc_perma, g_hc_doomed;
static char g_hc_name[16];

/*
 * The account's visits to friends' worlds (the launcher's co-op), the
 * friends' worlds the kit keeps, and the open worlds (The Hub first), by
 * name: their codes stay on the PC
 */
struct visit {
	int id, arrived, take_back;
	char name[16], world[32], address[128], login[32], password[40];
	char pin[64]; /* the host's key, for xi_tls_pin */
};
static struct visit g_visits[8];
static int g_nvisits, g_nfriends, g_nworlds;
static char g_friends[8][32];
static struct {
	char name[32], state[32];
	int up;
} g_worlds[8];
static char g_vi_code[256]; /* an invite typed or scanned */
/* the world picked: friends', then open worlds, then vi_code_at(): the code */
static int g_vi_from;

static int vi_code_at(void)
{
	return g_nfriends + g_nworlds;
}
static int g_vi_char; /* which of g_xchars travels */
static int g_visit_doomed = -1; /* the visit Y asked to take back */
static int g_visit_force = -1; /* the visit to bring home without things */
/*
 * Visit a world from the offline profile, with no world started here: the
 * requests go to the offline database (local_ask), not over the network.
 */
static int g_visit_direct;
enum { VI_FROM, VI_CHAR, VI_GO, VI_ROWS };

static void visit_row(int k, struct row *r)
{
	const struct visit *v = &g_visits[k];

	if (k < g_nvisits) {
		snprintf(r->left, sizeof(r->left), "%s in %s", v->name,
			 v->world);
		snprintf(r->right, sizeof(r->right), "%s",
			 k == g_visit_doomed ? "Y again: take back" :
			 v->arrived	     ? "Away" :
					       "Not there yet");
		r->colour = k == g_visit_doomed ? BAD_COLOUR : UI_GOLD;
		return;
	}
	switch (k - g_nvisits) {
	case VI_FROM:
		snprintf(r->left, sizeof(r->left), "World");
		if (g_vi_from >= g_nfriends && g_vi_from < vi_code_at())
			snprintf(r->right, sizeof(r->right), "%.14s, %.15s",
				 g_worlds[g_vi_from - g_nfriends].name,
				 g_worlds[g_vi_from - g_nfriends].state);
		else
			snprintf(r->right, sizeof(r->right), "%.31s",
				 g_vi_from < g_nfriends ? g_friends[g_vi_from] :
				 g_vi_code[0]		? g_vi_code :
							  "A: type  Y: scan");
		break;
	case VI_CHAR:
		snprintf(r->left, sizeof(r->left), "Character");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_nxchars ? g_xchars[g_vi_char].name : "None");
		break;
	default:
		snprintf(r->left, sizeof(r->left), "Travel");
		r->colour = UI_GOLD;
		break;
	}
}

static void mate_row(int k, struct row *r)
{
	static const char *const what[] = {
		"Main job", "Support job", "Role", "Mode", "", "Race", "Face",
	};
	const struct mate *m = &g_mate;

	if (k < MATE_SAVE || k == MATE_RACE || k == MATE_FACE)
		snprintf(r->left, sizeof(r->left), "%s", what[k]);
	switch (k) {
	case MATE_MJOB:
		snprintf(r->right, sizeof(r->right), "%s",
			 job_name((u8)m->mjob));
		break;
	case MATE_SJOB:
		snprintf(r->right, sizeof(r->right), "%s",
			 m->sjob ? job_name((u8)m->sjob) : "None");
		break;
	case MATE_ROLE:
		snprintf(r->right, sizeof(r->right), "%s", g_roles[m->role]);
		break;
	case MATE_MODE:
		snprintf(r->right, sizeof(r->right), "%s", g_modes[m->mode]);
		break;
	case MATE_SAVE:
		snprintf(r->left, sizeof(r->left), "Save jobs, role and mode");
		r->colour = UI_GOLD;
		break;
	case MATE_RACE:
		snprintf(r->right, sizeof(r->right), "%s",
			 g_new_race[m->race - 1]);
		r->colour = m->fixed ? UI_GREY : UI_WHITE;
		break;
	case MATE_FACE:
		snprintf(r->right, sizeof(r->right), "%d%c", m->face / 2 + 1,
			 'A' + m->face % 2);
		r->colour = m->fixed ? UI_GREY : UI_WHITE;
		break;
	case MATE_LOOK:
		snprintf(r->left, sizeof(r->left), "%s",
			 m->fixed ? "The look is set for good" :
			 g_mate_doomed == MATE_LOOK ?
				    "A again: set it for good" :
				    "Set this look for good");
		r->colour = m->fixed		       ? UI_GREY :
			    g_mate_doomed == MATE_LOOK ? BAD_COLOUR :
							 UI_WHITE;
		break;
	case MATE_RENAME:
		snprintf(r->left, sizeof(r->left), "Rename");
		snprintf(r->right, sizeof(r->right), "%s", m->name);
		break;
	default:
		snprintf(r->left, sizeof(r->left), "%s",
			 g_mate_doomed == MATE_DELETE ? "A again: delete" :
							"Delete this mate");
		r->colour = BAD_COLOUR;
		break;
	}
}

static void squad_row(int k, struct row *r)
{
	const struct mate *m = &g_mates[k];

	if (k == g_nmates) {
		snprintf(r->left, sizeof(r->left), "New squad mate");
		r->colour = UI_GREY;
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s", m->name);
	if (m->sub)
		snprintf(r->right, sizeof(r->right), "%s%d/%s%d",
			 job_name((u8)m->mjob), m->level, job_name((u8)m->sub),
			 m->sub_level);
	else
		snprintf(r->right, sizeof(r->right), "%s%d",
			 job_name((u8)m->mjob), m->level);
}

static void new_mate_row(int k, struct row *r)
{
	static const char *const what[] = { "Name", "Job", "Level" };

	if (k == NM_GO) {
		snprintf(r->left, sizeof(r->left), "Make this squad mate");
		r->colour = UI_GOLD;
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s", what[k]);
	if (k == NM_NAME)
		snprintf(r->right, sizeof(r->right), "%s",
			 g_nm_name[0] ? g_nm_name : "(A: type it)");
	else if (k == NM_JOB)
		snprintf(r->right, sizeof(r->right), "%s",
			 job_name((u8)g_nm_job));
	else
		snprintf(r->right, sizeof(r->right), "%d", g_nm_level);
}

static void hardcore_row(int k, struct row *r)
{
	const struct hc_char *c = &g_hcs[k - HC_LIST];

	switch (k) {
	case HC_MODE:
		snprintf(r->left, sizeof(r->left), "Mode");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_hc_modes[g_hc_mode]);
		return;
	case HC_NAME:
		snprintf(r->left, sizeof(r->left), "Name");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_hc_name[0] ? g_hc_name : "(A: type it)");
		return;
	case HC_PERMA:
		/* Era's second build is Era+: 2x what you earn by doing */
		snprintf(r->left, sizeof(r->left), "%s",
			 g_hc_mode == HC_ERA ? "Era+ (2x rates)" :
					       "Falls for good");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_hc_mode == 3			       ? "Yes" :
			 g_hc_mode != 4 && g_hc_mode != HC_ERA ? "No" :
			 g_hc_perma			       ? "Yes" :
								 "No");
		r->colour = g_hc_mode == 4 || g_hc_mode == HC_ERA ? UI_WHITE :
								    UI_GREY;
		return;
	case HC_GO:
		snprintf(r->left, sizeof(r->left), "%s",
			 g_hc_doomed ? "A again: begin" : "Begin");
		r->colour = g_hc_doomed ? BAD_COLOUR : UI_GOLD;
		return;
	default:
		break;
	}
	snprintf(r->left, sizeof(r->left), "%s %s", c->name, c->mode);
	if (c->dead)
		snprintf(r->right, sizeof(r->right), "fell after %s",
			 c->survived);
	else
		snprintf(r->right, sizeof(r->right), "%s%d %s", c->job,
			 c->level, c->survived);
	r->colour = c->dead ? UI_GREY : UI_WHITE;
}

static void xchar_row(int k, struct row *r)
{
	const struct xchar *c = &g_xchars[k];

	snprintf(r->left, sizeof(r->left), "%s", c->name);
	if (c->mode)
		snprintf(r->right, sizeof(r->right), "%s%s",
			 g_hc_modes[c->mode], c->pending ? " (soon)" : "");
}

/*
 * The offline server's settings: rates and switches it reads once, as it
 * starts. They are kept in LOCAL_DIR/settings/offline.lua, which it loads
 * over its own defaults. Step 0 of a setting is that default, and
 * writes nothing.
 */
#define SV_FILE LOCAL_DIR "/settings/offline.lua"
#define SV_STEPS 6
#define SV_KEYS 4
struct sv_setting {
	const char *name;
	/* the server's names, as "main.EXP_RATE" */
	const char *keys[SV_KEYS];
	const char *label[SV_STEPS];
	const char *value[SV_STEPS];
};

static const struct sv_setting g_sv[] = {
	{ "Experience",
	  { "main.EXP_RATE", "map.EXP_RATE" },
	  { "1x", "2x", "3x", "5x", "10x", "20x" },
	  { "1", "2", "3", "5", "10", "20" } },
	{ "Capacity points",
	  { "main.CAPACITY_RATE", "map.CAPACITY_RATE" },
	  { "1x", "2x", "3x", "5x", "10x", "20x" },
	  { "1", "2", "3", "5", "10", "20" } },
	{ "Gil from quests",
	  { "main.GIL_RATE" },
	  { "1x", "2x", "5x", "10x" },
	  { "1", "2", "5", "10" } },
	{ "Shop prices",
	  { "main.SHOP_PRICE" },
	  { "Normal", "Half", "Quarter", "Tenth" },
	  { "1", "0.5", "0.25", "0.1" } },
	{ "Skill-up chance",
	  { "map.SKILLUP_CHANCE_MULTIPLIER", "map.CRAFT_CHANCE_MULTIPLIER" },
	  { "1x", "2x", "5x", "10x" },
	  { "1", "2", "5", "10" } },
	{ "Experience lost at death",
	  { "map.EXP_LOSS_RATE" },
	  { "Normal", "Half", "None" },
	  { "1", "0.5", "0" } },
	{ "Monster HP",
	  { "map.MOB_HP_MULTIPLIER" },
	  { "Normal", "Half", "Double" },
	  { "1", "0.5", "2" } },
	{ "Starting gil",
	  { "main.START_GIL" },
	  { "10", "1,000", "10,000", "100,000", "1,000,000" },
	  { "10", "1000", "10000", "100000", "1000000" } },
	{ "Opening scene",
	  { "main.NEW_CHARACTER_CUTSCENE" },
	  { "On", "Off" },
	  { "1", "0" } },
	{ "All maps at the start",
	  { "main.ALL_MAPS" },
	  { "Off", "On" },
	  { "0", "1" } },
	{ "Auction house fees",
	  { "map.AH_BASE_FEE_SINGLE", "map.AH_BASE_FEE_STACKS",
	    "map.AH_TAX_RATE_SINGLE", "map.AH_TAX_RATE_STACKS" },
	  { "Normal", "None" },
	  { "", "0" } },
	{ "Fishing",
	  { "map.FISHING_ENABLE" },
	  { "Off", "On" },
	  { "false", "true" } },
	{ "Records of Eminence",
	  { "main.ENABLE_ROE" },
	  { "On", "Off" },
	  { "1", "0" } },
	/* the client's own: it keeps no server key */
	{ "Match dialogue lines", { NULL }, { "On", "Off" }, { "", "" } },
#ifdef LOCAL_FO
	/*
	 * Forever Offline's optional jobs, for players and squad mates. They
	 * come after the rows both titles have, as saved steps go by row.
	 */
	{ "Scholar and Dancer",
	  { "main.ENABLE_SCH_DNC" },
	  { "Off", "On" },
	  { "0", "1" } },
	{ "Geomancer and Rune Fencer",
	  { "main.ENABLE_GEO_RUN" },
	  { "Off", "On" },
	  { "0", "1" } },
#define SV_FO_ROWS 2
#else
#define SV_FO_ROWS 0
#endif
};
#define SV_COUNT ((int)ARRAY_SIZE(g_sv))
#define SV_MATCH (SV_COUNT - 1 - SV_FO_ROWS)
static int g_sv_step[ARRAY_SIZE(g_sv)];
static int g_sv_back; /* the profile the page came from */

static int sv_steps(int k)
{
	int n = 0;

	while (n < SV_STEPS && g_sv[k].label[n])
		++n;
	return n;
}

static void sv_read(void)
{
	char line[128];
	FILE *f = fopen(SV_FILE, "r");
	int k, step;

	memset(g_sv_step, 0, sizeof(g_sv_step));
	if (!f)
		return;
	while (fgets(line, sizeof(line), f))
		if (sscanf(line, "-- %d %d", &k, &step) == 2 && k >= 0 &&
		    k < SV_COUNT && step >= 0 && step < sv_steps(k))
			g_sv_step[k] = step;
	fclose(f);
}

static void sv_write(void)
{
	FILE *f;
	int any = 0;

	for (int k = 0; k < SV_COUNT; ++k)
		any |= g_sv_step[k] != 0;
	if (!any) {
		remove(SV_FILE);
		return;
	}
	f = fopen(SV_FILE, "w");
	if (!f)
		return;
	fputs("xi = xi or {}\nxi.settings = xi.settings or {}\n"
	      "xi.settings.main = xi.settings.main or {}\n"
	      "xi.settings.map = xi.settings.map or {}\n",
	      f);
	for (int k = 0; k < SV_COUNT; ++k) {
		fprintf(f, "-- %d %d\n", k, g_sv_step[k]);
		for (int i = 0; g_sv_step[k] && i < SV_KEYS && g_sv[k].keys[i];
		     ++i)
			fprintf(f, "xi.settings.%s = %s\n", g_sv[k].keys[i],
				g_sv[k].value[g_sv_step[k]]);
	}
	fclose(f);
}

/*
 * The characters, gil and auction house of the offline database. The
 * servers hold the file once they run, so these rows exist only before.
 */
#define SV_CHARS 8
#define SV_ALL_JOBS 0x7ffffe
struct sv_char {
	int id, job, level, jobs, gm;
	long gil;
	char name[16];
};
static struct sv_char g_svc[SV_CHARS];
static int g_sv_nchars, g_sv_char, g_sv_ah, g_sv_ah_ask;
static const long g_sv_gils[] = { 0, 1000, 10000, 100000, 1000000, 9999999 };
static const int g_sv_levels[] = { 1, 10, 20, 30, 40, 50, 60, 75, 99 };
static const struct {
	int id;
	const char *name;
} g_sv_items[] = {
	{ 4116, "Hi-Potion" },	  { 4132, "Hi-Ether" },
	{ 4145, "Elixir" },	  { 4155, "Remedy" },
	{ 4172, "Reraiser" },	  { 4181, "Instant Warp" },
	{ 4096, "Fire Crystal" }, { 1514, "Chocobo Ticket" },
};
static int g_sv_item;
enum {
	SV_CHAR,
	SV_GIL,
	SV_LEVEL,
	SV_JOBS,
	SV_GM,
	SV_ITEM,
	SV_AH,
	SV_COPY_FROM,
	SV_COPY_HOW,
	SV_COPY_GO,
	SV_DB_ROWS
};
/* the characters saved by Status's "Copy for offline" (charcopy.h) */
static char g_cc_names[CHARCOPY_NAMES][20];
static int g_cc_n, g_cc_at, g_cc_how, g_cc_ask;

/* the card's character of the snapshot's name, if there is one */
static void cc_pick(void)
{
	for (int i = 0; g_cc_n && i < g_sv_nchars; ++i)
		if (!strcasecmp(g_svc[i].name, g_cc_names[g_cc_at]))
			g_sv_char = i;
}

static int sv_got(void *user, int n, char **v, char **names)
{
	struct sv_char *c;

	(void)names;
	if (n < 7 || g_sv_nchars >= SV_CHARS)
		return 0;
	c = &g_svc[g_sv_nchars++];
	c->id = atoi(v[0] ? v[0] : "0");
	snprintf(c->name, sizeof(c->name), "%s", v[1] ? v[1] : "?");
	c->gil = atol(v[2] ? v[2] : "0");
	c->job = atoi(v[3] ? v[3] : "0");
	c->level = atoi(v[4] ? v[4] : "0");
	c->jobs = atoi(v[5] ? v[5] : "0");
	c->gm = atoi(v[6] ? v[6] : "0");
	return 0;
}

static int sv_count_got(void *user, int n, char **v, char **names)
{
	(void)names;
	if (n > 0 && v[0])
		*(int *)user = atoi(v[0]);
	return 0;
}

/* adds a piece to the statement in q */
static void sql_add(char *q, size_t n, const char *fmt, ...)
{
	size_t at = strlen(q);
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(q + at, n - at, fmt, ap);
	va_end(ap);
}

static void sv_db_read(void)
{
	char q[500] = "";

	g_sv_nchars = g_sv_ah = g_sv_ah_ask = 0;
	sql_add(q, sizeof(q), "SELECT c.charid, c.charname, ");
	sql_add(q, sizeof(q), "COALESCE((SELECT quantity FROM char_inventory ");
	sql_add(q, sizeof(q),
		"i WHERE i.charid = c.charid AND i.location = 0 ");
	sql_add(q, sizeof(q), "AND i.itemId = 65535), 0), s.mjob, s.mlvl, ");
	sql_add(q, sizeof(q), "(SELECT unlocked FROM char_jobs j ");
	sql_add(q, sizeof(q), "WHERE j.charid = c.charid), c.gmlevel ");
	sql_add(q, sizeof(q), "FROM chars c JOIN char_stats s ");
	sql_add(q, sizeof(q), "ON s.charid = c.charid ORDER BY c.charid ");
	sql_add(q, sizeof(q), "LIMIT 8");
	local_sql(q, sv_got, NULL);
	local_sql("SELECT COUNT(*) FROM auction_house", sv_count_got, &g_sv_ah);
	if (g_sv_char >= g_sv_nchars)
		g_sv_char = 0;
	g_cc_n = charcopy_list(g_cc_names, CHARCOPY_NAMES);
	g_cc_ask = 0;
	if (g_cc_at >= g_cc_n)
		g_cc_at = 0;
}

/* the row of "Back to defaults" */
static int sv_defaults(void)
{
	return SV_COUNT + (g_sv_nchars ? SV_DB_ROWS : 0);
}

static void sv_gil_set(struct sv_char *c, long gil)
{
	char q[200] = "";

	sql_add(q, sizeof(q), "UPDATE char_inventory SET quantity = %ld ", gil);
	sql_add(q, sizeof(q), "WHERE charid = %d AND location = 0 ", c->id);
	sql_add(q, sizeof(q), "AND itemId = 65535");
	if (local_sql(q, NULL, NULL))
		c->gil = gil;
}

static void sv_level_set(struct sv_char *c, int level)
{
	char col[8], q[400] = "";
	int i;

	if (c->job < 1 || c->job > 22)
		return;
	for (i = 0; g_jobs[c->job][i]; ++i)
		col[i] = (char)tolower((unsigned char)g_jobs[c->job][i]);
	col[i] = 0;
	sql_add(q, sizeof(q), "UPDATE char_jobs SET %s = %d, ", col, level);
	sql_add(q, sizeof(q), "genkai = MAX(genkai, %d) ", level);
	sql_add(q, sizeof(q), "WHERE charid = %d; ", c->id);
	sql_add(q, sizeof(q), "UPDATE char_stats SET mlvl = %d ", level);
	sql_add(q, sizeof(q), "WHERE charid = %d; ", c->id);
	sql_add(q, sizeof(q), "UPDATE char_exp SET %s = 0 ", col);
	sql_add(q, sizeof(q), "WHERE charid = %d", c->id);
	if (local_sql(q, NULL, NULL))
		c->level = level;
}

/* every job on, each at level 1 or more */
static void sv_jobs_set(struct sv_char *c)
{
	char q[700] = "";

	sql_add(q, sizeof(q), "UPDATE char_jobs SET unlocked = %d",
		SV_ALL_JOBS);
	for (int j = 1; j <= 22; ++j) {
		const char *n = g_jobs[j];

		sql_add(q, sizeof(q), ", %c%c%c = MAX(%c%c%c, 1)",
			tolower(n[0]), tolower(n[1]), tolower(n[2]),
			tolower(n[0]), tolower(n[1]), tolower(n[2]));
	}
	sql_add(q, sizeof(q), " WHERE charid = %d", c->id);
	if (local_sql(q, NULL, NULL))
		c->jobs = SV_ALL_JOBS;
}

/*
 * The commands the character may use. At 0 its GM flags go too: hidden,
 * it could not use the command that shows it again.
 */
static void sv_gm_set(struct sv_char *c, int level)
{
	char q[200] = "";

	sql_add(q, sizeof(q), "UPDATE chars SET gmlevel = %d ", level);
	sql_add(q, sizeof(q), "WHERE charid = %d", c->id);
	if (!level)
		sql_add(q, sizeof(q),
			"; UPDATE char_flags SET gmModeEnabled = 0, "
			"gmHiddenEnabled = 0 WHERE charid = %d",
			c->id);
	if (local_sql(q, NULL, NULL))
		c->gm = level;
}

static void gm_right(struct row *r, int level)
{
	if (level)
		snprintf(r->right, sizeof(r->right), "%d", level);
	else
		snprintf(r->right, sizeof(r->right), "Off");
	r->colour = level ? UI_GOLD : UI_WHITE;
}

static void gm_row(int k, struct row *r)
{
	snprintf(r->left, sizeof(r->left), "%s", g_xchars[k].name);
	gm_right(r, g_xchars[k].gm);
}

/* one step of a GM level, kept from 0 to GM_MOST */
static int gm_step(int level, int dir)
{
	level += dir;
	return level < 0 ? 0 : level > GM_MOST ? GM_MOST : level;
}

/* one stack of the item in the first free inventory slot */
static int sv_item_give(const struct sv_char *c, int item)
{
	char q[800] = "";

	sql_add(q, sizeof(q), "INSERT INTO char_inventory ");
	sql_add(q, sizeof(q), "(charid, location, slot, itemId, quantity) ");
	sql_add(q, sizeof(q), "SELECT %d, 0, (WITH RECURSIVE n(s) AS ", c->id);
	sql_add(q, sizeof(q), "(SELECT 1 UNION ALL SELECT s + 1 FROM n ");
	sql_add(q, sizeof(q), "WHERE s < 80) SELECT MIN(s) FROM n WHERE s ");
	sql_add(q, sizeof(q), "NOT IN (SELECT slot FROM char_inventory ");
	sql_add(q, sizeof(q), "WHERE charid = %d AND location = 0) ", c->id);
	sql_add(q, sizeof(q), "AND s <= (SELECT inventory FROM char_storage ");
	sql_add(q, sizeof(q), "WHERE charid = %d)), %d, ", c->id, item);
	sql_add(q, sizeof(q), "MAX(1, (SELECT stackSize FROM item_basic ");
	sql_add(q, sizeof(q), "WHERE itemid = %d))", item);
	return local_sql(q, NULL, NULL);
}

/* the step of table after (dir 1) or before (-1) v, kept in range */
static int sv_step_of(const long *table, int n, long v, int dir)
{
	int at = 0;

	for (int i = 0; i < n; ++i)
		if (table[i] <= v)
			at = i;
	if (dir > 0 && table[at] <= v && at + 1 < n)
		++at;
	else if (dir < 0 && table[at] >= v && at > 0)
		--at;
	return at;
}

static void sv_db_row(int k, struct row *r)
{
	const struct sv_char *c = &g_svc[g_sv_char];

	switch (k) {
	case SV_CHAR:
		snprintf(r->left, sizeof(r->left), "Character");
		snprintf(r->right, sizeof(r->right), "%s", c->name);
		break;
	case SV_GIL:
		snprintf(r->left, sizeof(r->left), "  Gil");
		snprintf(r->right, sizeof(r->right), "%ld", c->gil);
		break;
	case SV_LEVEL:
		snprintf(r->left, sizeof(r->left), "  Level of the job");
		snprintf(r->right, sizeof(r->right), "%s %d", job_name(c->job),
			 c->level);
		break;
	case SV_JOBS:
		snprintf(r->left, sizeof(r->left), "  Jobs");
		snprintf(r->right, sizeof(r->right), "%s",
			 (c->jobs & SV_ALL_JOBS) == SV_ALL_JOBS ?
				 "all unlocked" :
				 "A: unlock all");
		break;
	case SV_GM:
		snprintf(r->left, sizeof(r->left), "  GM level");
		gm_right(r, c->gm);
		break;
	case SV_ITEM:
		snprintf(r->left, sizeof(r->left), "  Give item");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_sv_items[g_sv_item].name);
		break;
	case SV_COPY_FROM:
		snprintf(r->left, sizeof(r->left), "Copy a character in");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_cc_n ? g_cc_names[g_cc_at] : "none saved");
		r->colour = g_cc_n ? UI_WHITE : UI_GREY;
		break;
	case SV_COPY_HOW:
		if (g_cc_how == CHARCOPY_NEW)
			snprintf(r->left, sizeof(r->left),
				 "  As a new character");
		else
			snprintf(r->left, sizeof(r->left), "  Onto %s",
				 c->name);
		snprintf(r->right, sizeof(r->right), "%s",
			 g_cc_how == CHARCOPY_NEW   ? "new" :
			 g_cc_how == CHARCOPY_MERGE ? "merge" :
						      "replace");
		break;
	case SV_COPY_GO:
		snprintf(r->left, sizeof(r->left), "  Copy");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_cc_ask ? "A again: copy" : "A: copy");
		r->colour = g_cc_ask ? BAD_COLOUR : UI_WHITE;
		break;
	default:
		snprintf(r->left, sizeof(r->left), "Auction house");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_sv_ah_ask ? "A again: clear" : "");
		if (!g_sv_ah_ask)
			snprintf(r->right, sizeof(r->right), "%d listed",
				 g_sv_ah);
		r->colour = g_sv_ah_ask ? BAD_COLOUR : UI_WHITE;
		break;
	}
}

static void server_row(int k, struct row *r)
{
	if (k >= SV_COUNT && k < sv_defaults()) {
		sv_db_row(k - SV_COUNT, r);
		return;
	}
	if (k == sv_defaults()) {
		snprintf(r->left, sizeof(r->left), "Back to defaults");
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s", g_sv[k].name);
	snprintf(r->right, sizeof(r->right), "%s", g_sv[k].label[g_sv_step[k]]);
	r->colour = g_sv_step[k] ? UI_GOLD : UI_WHITE;
}

static void title_go(int page, int at);
static void update_row(int k, struct row *r);
static int update_rows(void);
static const char *update_app(void);

/*
 * The other offline title (the LSB one in the Forever Offline build, and
 * the other way round). Both read the same profiles, so each lists the
 * other's offline profile. A on it closes this app and starts the other
 * one through the system's chainloader, which hands it JUMP_ARG. The
 * other app then plays offline at once. Without that profile, a row of
 * its own does the same. A .3dsx cannot do this: the Homebrew Launcher
 * has no title to jump from.
 */
#ifdef OTHER_SERVER
#define OTHER_TITLE (0x0004000000000000ull | ((u64)(OTHER_ID) << 8))
#define JUMP_ARG "xi-offline"
static int g_other; /* the other title is installed */

static int other_installed(void)
{
	AM_TitleEntry e;
	u64 id = OTHER_TITLE;
	int ok;

	if (envIsHomebrew() || R_FAILED(amInit()))
		return 0;
	ok = R_SUCCEEDED(AM_GetTitleInfo(MEDIATYPE_SD, 1, &id, &e));
	amExit();
	return ok;
}

static int other_profile(int k)
{
	return k < g_nprofiles && !strcmp(g_profiles[k].server, OTHER_SERVER);
}

static int other_row(void)
{
	for (int k = 0; k < g_nprofiles; ++k)
		if (other_profile(k))
			return 0;
	return g_other;
}

/* whether the other app started this one to play offline */
static int jumped_here(void)
{
	char arg[sizeof(JUMP_ARG)] = "";
	u8 hmac[0x20];
	u64 from = 0;
	bool got = false;

	if (envIsHomebrew() ||
	    R_FAILED(APT_ReceiveDeliverArg(arg, sizeof(arg), hmac, &from,
					   &got)) ||
	    !got)
		return 0;
	log_line("started by %016llx\n", (unsigned long long)from);
	return !memcmp(arg, JUMP_ARG, sizeof(JUMP_ARG));
}

/* 1 when this app is to close so that the other one starts */
static int other_jump(void)
{
	if (!g_other) {
		snprintf(g_title_said, sizeof(g_title_said),
			 "Install the %s CIA to play this.", OTHER_APP);
		return 0;
	}
	aptSetChainloader(OTHER_TITLE, MEDIATYPE_SD);
	aptSetChainloaderArgs(JUMP_ARG, sizeof(JUMP_ARG), NULL);
	return 1;
}
#else
static int other_profile(int k)
{
	(void)k;
	return 0;
}

static int other_row(void)
{
	return 0;
}
#endif

/* the profiles page's last row, which opens the Updates page */
static int updates_at(void)
{
	return g_nprofiles + 3 + other_row();
}

/*
 * The Sign in page shows its rows in sections under headings. The rows
 * keep their numbers (the profiles, then New profile, Scan QR code, Play
 * offline, the other app and Updates), so the cursor is still one of
 * them. g_signs is the order shown: a row, or a heading as HEAD_ONLINE,
 * HEAD_HERE or HEAD_MORE.
 */
#define HEAD_ONLINE -1
#define HEAD_HERE -2
#define HEAD_MORE -3
static short g_signs[NET_PROFILES + 12];
static int g_nsigns;
static int g_local_ok; /* local_available(), read once */

/* a profile that plays Forever Offline: its world, the PC's or a visit */
static int profile_fo(int k)
{
	const struct net_profile *p = &g_profiles[k];

	return !strcmp(p->set, "xifo") || !strcmp(p->server, "local-fo") ||
	       p->home[0];
}

/* a profile that plays on this 3DS, in this app or the other */
static int profile_here(int k)
{
	return !strcmp(g_profiles[k].server, LOCAL_SERVER) || other_profile(k);
}

static void picks_make(void)
{
	int n = 0, here = 0;

	for (int k = 0; k < g_nprofiles; ++k) {
		if (profile_here(k))
			continue;
		if (!n)
			g_signs[n++] = HEAD_ONLINE;
		g_signs[n++] = (short)k;
	}
	g_signs[n++] = HEAD_HERE;
	for (int k = 0; k < g_nprofiles; ++k) {
		if (!profile_here(k))
			continue;
		g_signs[n++] = (short)k;
		here |= !strcmp(g_profiles[k].server, LOCAL_SERVER);
	}
	/* Play offline makes the offline profile: once there, it is enough */
	if (!here || !g_local_ok)
		g_signs[n++] = (short)(g_nprofiles + 2);
	if (other_row())
		g_signs[n++] = (short)(g_nprofiles + 3);
	g_signs[n++] = HEAD_MORE;
	g_signs[n++] = (short)g_nprofiles;
	g_signs[n++] = (short)(g_nprofiles + 1);
	g_signs[n++] = (short)updates_at();
	g_nsigns = n;
}

/* where row k shows, or the first row when it does not */
static int pick_of(int k)
{
	for (int v = 0; v < g_nsigns; ++v)
		if (g_signs[v] == k)
			return v;
	for (int v = 0; v < g_nsigns; ++v)
		if (g_signs[v] >= 0)
			return v;
	return 0;
}

/* the window's top kept so that v shows, with its heading when above it */
static void pick_view(int v, int *top)
{
	if (v > 0 && g_signs[v - 1] < 0 && *top == v)
		*top = v - 1;
	if (v < *top)
		*top = v;
	if (v >= *top + PAGE_ROWS)
		*top = v - PAGE_ROWS + 1;
}

/* the D-pad, L and R on the Sign in page, over the headings */
static void picks_move(u32 down)
{
	int v, dir = down & (KEY_DUP | KEY_L) ? -1 : 1;

	picks_make();
	v = pick_of(g_title_at);
	list_move(down, g_nsigns, PAGE_ROWS, &v, &g_title_top);
	while (g_signs[v] < 0) {
		/* L at the top heading: down to the first row */
		if (dir < 0 && v == 0 && !(down & KEY_DUP))
			dir = 1;
		v = (v + dir + g_nsigns) % g_nsigns;
	}
	g_title_at = g_signs[v];
	pick_view(v, &g_title_top);
}

static void profile_row(int k, struct row *r)
{
	if (k < g_nprofiles) {
		snprintf(r->left, sizeof(r->left), "%s", g_profiles[k].label);
		snprintf(r->right, sizeof(r->right), "%s",
			 k == g_forget	    ? "X again: forget" :
			 other_profile(k) ? "other app" :
					    g_profiles[k].server);
		r->colour = k == g_forget ? BAD_COLOUR : UI_WHITE;
		r->art = (u8)(1 + profile_fo(k));
	} else if (k == updates_at()) {
		snprintf(r->left, sizeof(r->left), "Updates");
		snprintf(r->right, sizeof(r->right), "%s",
			 xi_release[0] ? xi_release : "");
		snprintf(r->tag, sizeof(r->tag), "UP");
		r->tag_colour = 0x3C5A8CFFu;
#ifdef OTHER_SERVER
	} else if (k == g_nprofiles + 3) {
		snprintf(r->left, sizeof(r->left), "%s", OTHER_PLAY);
		snprintf(r->right, sizeof(r->right), "other app");
		r->art = (u8)(1 + !strcmp(OTHER_SERVER, "local-fo"));
#endif
	} else if (k == g_nprofiles + 2) {
		snprintf(r->left, sizeof(r->left), "Play offline");
		r->art = (u8)(1 + !strcmp(LOCAL_SERVER, "local-fo"));
	} else {
		snprintf(r->left, sizeof(r->left), "%s",
			 k == g_nprofiles ? "New profile" : "Scan QR code");
		snprintf(r->tag, sizeof(r->tag), "%s",
			 k == g_nprofiles ? "+" : "QR");
		r->tag_colour = 0x3C5A8CFFu;
	}
}

static void title_row(int k, struct row *r)
{
	static const row_of xifo_rows[] = {
		xchar_row,    squad_row, mate_row,   new_mate_row,
		hardcore_row, visit_row, server_row, gm_row,
	};

	if (g_title_page == TITLE_UPDATE) {
		update_row(k, r);
		return;
	}
	if (g_title_page >= TITLE_XCHARS) {
		xifo_rows[g_title_page - TITLE_XCHARS](k, r);
		return;
	}
	if (g_title_page == TITLE_CREATE) {
		new_row(k, r);
		return;
	}
	if (g_title_page == TITLE_MENU) {
		snprintf(r->left, sizeof(r->left), "%s", g_title_menu[k]);
		if (k == MENU_HOME && g_xifo_away) {
			snprintf(r->left, sizeof(r->left), "Come home");
			snprintf(r->right, sizeof(r->right), "%s",
				 g_home_force ? "A again: without them" :
						"Your PC must be on");
		}
		if (k == 0)
			snprintf(r->right, sizeof(r->right), "%d",
				 g_login.ncharacters);
		return;
	}
	if (g_title_page == TITLE_CHARS) {
		snprintf(r->left, sizeof(r->left), "%s",
			 g_login.characters[k].name);
		if (g_title_deleting && k == g_title_doomed) {
			snprintf(r->right, sizeof(r->right), "A again: delete");
			r->colour = BAD_COLOUR;
		} else if (k == g_profiles[g_profile].character) {
			snprintf(r->right, sizeof(r->right), "Default");
		}
		return;
	}
	if (g_signs[k] >= 0) {
		profile_row(g_signs[k], r);
		return;
	}
	r->head = 1;
	snprintf(r->left, sizeof(r->left), "%s",
		 g_signs[k] == HEAD_ONLINE ? "ONLINE" :
		 g_signs[k] == HEAD_HERE	  ? "ON THIS 3DS" :
					    "MORE");
}

/* the rows of the page shown */
static int title_rows(void)
{
	switch (g_title_page) {
	case TITLE_PROFILES:
		picks_make();
		return g_nsigns;
	case TITLE_CHARS:
		return g_login.ncharacters;
	case TITLE_MENU:
		return g_xifo	   ? MENU_GM + g_xifo_gm :
		       g_xifo_away ? MENU_HOME + 1 :
				     3;
	case TITLE_CREATE:
		return NEW_GO + 1;
	case TITLE_XCHARS:
	case TITLE_GM:
		return g_nxchars;
	case TITLE_SQUAD:
		return g_nmates + (g_nmates < g_mates_most);
	case TITLE_MATE:
		return MATE_ROWS;
	case TITLE_MATE_NEW:
		return NM_ROWS;
	case TITLE_VISIT:
		return g_nvisits + VI_ROWS;
	case TITLE_SERVER:
		return sv_defaults() + 1;
	case TITLE_UPDATE:
		return update_rows();
	default:
		return HC_LIST + g_nhcs;
	}
}

/*
 * The sign-in pages' character, on the top screen's right: the one the
 * page is about, standing in the game's idle motion. Its pieces stay
 * read once the title is left, so the zone finds them ready.
 */
#define TITLE_ME 0x7f000001u
#define TITLE_EYE_Y -1.0f /* the game's y is down */
#define TITLE_EYE_Z -5.0f
#define TITLE_ME_X 1.15f /* across from the middle, to the right */
#define TITLE_ME_YAW 1.25f /* facing us, turned a little to the words */
#define TITLE_WAVE_MS 5000
static int g_title_me; /* the character drawn, 0 none */
static float g_title_size = 1.0f; /* its race's, for the camera */
static u64 g_title_tick, g_title_waved;

/* a character on the account, by its id: its race and look */
static int login_look(u32 id, int *race, u16 look[9])
{
	for (int k = 0; k < g_login.ncharacters; ++k) {
		const struct xi_character *c = &g_login.characters[k];

		if (c->id != id)
			continue;
		*race = c->race;
		memcpy(look, c->look, sizeof(c->look));
		return 1;
	}
	return 0;
}

/* the character the page is about, or 0 */
static int title_char(int *race, u16 look[9])
{
	const struct mate *m = NULL;

	memset(look, 0, 9 * sizeof(*look));
	switch (g_title_page) {
	case TITLE_CHARS:
		if (g_title_at >= g_login.ncharacters)
			return 0;
		*race = g_login.characters[g_title_at].race;
		memcpy(look, g_login.characters[g_title_at].look,
		       9 * sizeof(*look));
		return 1;
	case TITLE_CREATE:
		/* the face slot is the face, then hair A or B */
		*race = g_new.race;
		look[0] = (u16)(g_new.face * 2 + g_new.hair);
		return 1;
	case TITLE_XCHARS:
	case TITLE_GM:
		return g_title_at < g_nxchars &&
		       login_look((u32)g_xchars[g_title_at].id, race, look);
	case TITLE_SQUAD:
		if (g_title_at < g_nmates)
			m = &g_mates[g_title_at];
		break;
	case TITLE_MATE:
		m = &g_mate;
		break;
	case TITLE_VISIT:
		return g_nxchars &&
		       login_look((u32)g_xchars[g_vi_char].id, race, look);
	default:
		return 0;
	}
	if (!m || m->race < 1 || m->race > 8)
		return 0;
	/* a mate has no gear of its own to show */
	*race = m->race;
	look[0] = (u16)m->face;
	return 1;
}

/*
 * How large each race is beside a Hume, for the camera to keep it the
 * same size on the screen, clear of the words
 */
static float race_size(int race)
{
	static const float size[] = { 1.0f,  1.0f,  1.0f, 1.1f, 1.1f,
				      0.55f, 0.55f, 1.0f, 1.4f };

	return race >= 1 && race <= 8 ? size[race] : 1.0f;
}

static void title_camera(C3D_Mtx *proj, C3D_Mtx *view)
{
	float k = g_title_size;
	C3D_FVec eye = FVec3_New(0.0f, k * TITLE_EYE_Y, k * TITLE_EYE_Z);
	C3D_FVec at = FVec3_New(0.0f, k * (TITLE_EYE_Y + 0.1f), 0.0f);

	Mtx_LookAt(view, eye, at, FVec3_New(0.0f, -1.0f, 0.0f), true);
	/* the game's across turned back, as camera() does */
	for (int k = 0; k < 4; ++k)
		view->r[0].c[k] = -view->r[0].c[k];
	Mtx_PerspTilt(proj, C3D_AngleFromDegrees(30.0f), C3D_AspectRatioTop,
		      0.5f, 20.0f, true);
}

/*
 * Before the frame: the page's character set, or taken away, and posed.
 * On the Visit page it waves now and then, as if leaving.
 */
static void title_pose(void)
{
	float at[3] = { TITLE_ME_X, 0.0f, 0.0f };
	u64 now = osGetTime();
	float dt = g_title_tick ? (float)(now - g_title_tick) / 1000.0f : 0.0f;
	C3D_Mtx proj, view;
	u16 look[9];
	int race = 0;

	g_title_tick = now;
	if (!title_char(&race, look)) {
		if (g_title_me)
			gear_remove(TITLE_ME);
		g_title_me = 0;
		return;
	}
	g_title_size = race_size(race);
	at[0] = g_title_size * TITLE_ME_X;
	gear_focus(at);
	g_title_me = gear_set(TITLE_ME, race, look, at, TITLE_ME_YAW, GEAR_IDLE,
			      1.0f);
	if (g_title_me && g_title_page == TITLE_VISIT &&
	    now - g_title_waved > TITLE_WAVE_MS) {
		g_title_waved = now;
		gear_play(TITLE_ME, gear_named("wav"));
	}
	title_camera(&proj, &view);
	gear_pose(&proj, &view, fminf(dt, 0.1f));
}

/* the character over the top screen's picture */
static void title_scene(void)
{
	/* over the viewer's shoulder */
	static const float to_light[3] = { 0.6f, -0.7f,
					   TITLE_EYE_Z < 0.0f ? -0.6f : 0.6f };
	static const float colour[3] = { 1.0f, 1.0f, 1.0f };
	C3D_Mtx proj, view;
	u32 draws = 0, tris = 0;

	if (!g_title_me)
		return;
	title_camera(&proj, &view);
	C3D_FrameDrawOn(g_top);
	C3D_CullFace(GPU_CULL_NONE);
	set_pass(0);
	fog(0);
	gear_light(g_char_shade ? to_light : NULL, SUN_SHARE, colour);
	gear_draw(&proj, &view, &draws, &tris);
	C3D_BindProgram(&g_prog);
	set_attributes();
}

/* the title left: its character goes, its pieces stay */
static void title_scene_end(void)
{
	if (g_title_me)
		gear_remove(TITLE_ME);
	g_title_me = 0;
	g_title_tick = 0;
}

/* which art the page's top screen wears: 1 the XIFO emblem, 0 the crystal */
static int title_fo(void)
{
	int k = g_title_at;

	if (g_title_page == TITLE_UPDATE)
		return !strcmp(update_app(), "offline-fo");
	if (g_title_page == TITLE_SERVER)
		return profile_fo(g_sv_back);
	if (g_title_page != TITLE_PROFILES)
		return g_xifo || profile_fo(g_profile);
	if (k < g_nprofiles)
		return profile_fo(k);
#ifdef OTHER_SERVER
	if (k == g_nprofiles + 3 && other_row())
		return !strcmp(OTHER_SERVER, "local-fo");
#endif
	if (k == g_nprofiles + 2)
		return !strcmp(LOCAL_SERVER, "local-fo");
	return !strcmp(update_app(), "offline-fo");
}

/* what a profile is, on the top screen's card, and its tag's colour */
static const char *profile_kind(int k, u32 *colour)
{
	const struct net_profile *p = &g_profiles[k];

	if (other_profile(k)) {
		*colour = 0xA8742CFFu;
		return "OTHER APP";
	}
	if (!strcmp(p->server, LOCAL_SERVER)) {
		*colour = 0x2E8C56FFu;
		return "THIS 3DS";
	}
	if (p->home[0]) {
		*colour = 0x2A8CA8FFu;
		return "VISIT";
	}
	if (!strcmp(p->set, "xifo")) {
		*colour = 0x7A54B8FFu;
		return "PC LINK";
	}
	*colour = POL_LIT;
	return "ONLINE";
}

/* the top screen's card: the lit row on Sign in, else the page */
struct top_card {
	const char *kind;
	u32 colour;
	char name[64], line[80], right[40], more[80];
};

static void sign_in_card(struct top_card *c)
{
	int k = g_title_at;
	char path[64];
	struct stat st;

	c->colour = 0x3C5A8CFFu;
	if (k < g_nprofiles) {
		const struct net_profile *p = &g_profiles[k];

		c->kind = profile_kind(k, &c->colour);
		snprintf(c->name, sizeof(c->name), "%s", p->label);
		if (other_profile(k)) {
#ifdef OTHER_SERVER
			snprintf(c->line, sizeof(c->line), "%s", OTHER_APP);
#endif
			snprintf(c->more, sizeof(c->more),
				 "A closes this app and starts that one.");
			return;
		}
		snprintf(c->line, sizeof(c->line), "%s", p->server);
		if (!strcmp(p->server, LOCAL_SERVER)) {
			snprintf(c->more, sizeof(c->more), "%s",
				 g_local_ok ? "Your world on this card." :
					      "This app has no offline server.");
			return;
		}
		if (p->version[0])
			snprintf(c->right, sizeof(c->right), "%s / %d.%d.%d",
				 p->version, p->loader[0], p->loader[1],
				 p->loader[2]);
		else
			snprintf(c->right, sizeof(c->right),
				 "net.txt's versions");
		net_account_path(k, path, sizeof(path));
		snprintf(c->more, sizeof(c->more), "%s",
			 stat(path, &st) ? "No saved sign-in yet." :
					   "Sign-in saved.");
		return;
	}
	if (k == updates_at()) {
		c->kind = "APP";
		snprintf(c->name, sizeof(c->name), "Updates");
		snprintf(c->line, sizeof(c->line), "This app: %s",
			 xi_release[0] ? xi_release : "a local build");
		snprintf(c->more, sizeof(c->more),
			 "Checks for a newer app and offline card.");
		return;
	}
#ifdef OTHER_SERVER
	if (k == g_nprofiles + 3) {
		c->kind = "OTHER APP";
		c->colour = 0xA8742CFFu;
		snprintf(c->name, sizeof(c->name), "%s", OTHER_PLAY);
		snprintf(c->line, sizeof(c->line), "%s", OTHER_APP);
		snprintf(c->more, sizeof(c->more),
			 "A closes this app and starts that one.");
		return;
	}
#endif
	if (k == g_nprofiles + 2) {
		c->kind = "THIS 3DS";
		c->colour = 0x2E8C56FFu;
		snprintf(c->name, sizeof(c->name), "Play offline");
		snprintf(c->line, sizeof(c->line), "%s",
			 g_local_ok ? "With the server inside this app." :
				      "No server here: the viewer only.");
		return;
	}
	c->kind = "ADD";
	snprintf(c->name, sizeof(c->name), "%s",
		 k == g_nprofiles ? "New profile" : "Scan QR code");
	snprintf(c->line, sizeof(c->line), "%s",
		 k == g_nprofiles ? "Type a server's address." :
				    "From the code the PC server shows.");
}

/* the pages after Sign in: the profile's kind, the page and its use */
static void page_card(struct top_card *c, const char *title)
{
	static const char *const uses[] = {
		"",
		"Who to play. Y makes the default.",
		"What to do with this profile.",
		"Make a new adventurer.",
		"Whose squad to set up.",
		"The mates who fight beside you.",
		"How this mate fights.",
		"Hire a new squad mate.",
		"A character with harder rules.",
		"Play in another Forever Offline world.",
		"This 3DS's offline server and save.",
		"Unlocks the server's ! commands.",
		"Keep the app and its offline card new.",
	};

	if (g_title_page == TITLE_UPDATE) {
		c->kind = "APP";
		c->colour = 0x3C5A8CFFu;
	} else if (g_title_page == TITLE_SERVER) {
		c->kind = "THIS 3DS";
		c->colour = 0x2E8C56FFu;
	} else {
		c->kind = profile_kind(g_profile, &c->colour);
	}
	snprintf(c->name, sizeof(c->name), "%s", title);
	snprintf(c->line, sizeof(c->line), "%s", uses[g_title_page]);
	if (g_title_page == TITLE_CHARS && g_title_deleting)
		snprintf(c->line, sizeof(c->line),
			 "A twice deletes the one lit. It cannot come back.");
}

/* the pages walked to this one, as "Sign in > catseye > Characters" */
static void title_path(char *s, size_t n, const char *title)
{
	const char *at = g_profiles[g_profile].label;
	const char *who = g_nxchars ? g_xchars[g_xchar].name : "";

	switch (g_title_page) {
	case TITLE_PROFILES:
		snprintf(s, n, "Sign in");
		break;
	case TITLE_UPDATE:
	case TITLE_SERVER:
		snprintf(s, n, "Sign in / %s", title);
		break;
	case TITLE_MENU:
		snprintf(s, n, "Sign in / %s", at);
		break;
	case TITLE_SQUAD:
	case TITLE_MATE_NEW:
		snprintf(s, n, "Sign in / %s / Squad / %s", at, who);
		break;
	case TITLE_MATE:
		snprintf(s, n, "Sign in / %s / Squad / %s / %s", at, who,
			 title);
		break;
	default:
		snprintf(s, n, "Sign in / %s / %s", at, title);
		break;
	}
}

/* how much of s one row w wide holds, broken at a space where it can be */
static int small_row(const char *s, float w)
{
	char t[64];
	int n = 0, space = 0;

	while (s[n] && n < (int)sizeof(t) - 1) {
		t[n] = s[n];
		t[n + 1] = 0;
		if (ui_small_width(t) > w)
			return space ? space : n;
		if (s[n++] == ' ')
			space = n;
	}
	return s[n] && space ? space : n;
}

/* what was said, on a box from y down as tall as it needs; the box's foot */
static float title_say(const char *said, float y, float right, u32 bar,
		       u32 ink)
{
	enum { SAY_ROWS = 3, SAY_H = 12 };
	char row[SAY_ROWS][300];
	float w = right - 36, foot;
	int n = 0;

	while (*said && n < SAY_ROWS) {
		int k = small_row(said, w);

		if (n == SAY_ROWS - 1)
			k = (int)strlen(said);
		snprintf(row[n], sizeof(row[n]), "%.*s", k, said);
		fit_small(row[n++], sizeof(row[0]), w);
		said += k;
	}
	foot = y + 6 + n * SAY_H;
	ui_fill(16, y, right, foot, 0x00000090u);
	ui_fill(16, y, 19, foot, bar);
	for (int k = 0; k < n; ++k)
		ui_print_small(26, y + 3 + k * SAY_H, row[k], ink);
	return foot;
}

/*
 * The top screen of the sign-in pages: the app's band (the art of the
 * lit profile's game, the release), the game's logo, a card saying what
 * the lit row or the page is, what was said on a box of its own, and the
 * pages walked to here. With the page's character on the right, all of
 * it keeps to the left.
 */
static void title_top(const char *doing, const char *title)
{
	const char *head = "FINAL FANTASY XI";
	int fo = title_fo();
	/* the middle of the words: the screen's, or left of the character */
	float mid = g_title_me ? 144.0f : UI_TOP_W / 2.0f;
	float right = g_title_me ? 2 * mid - 16 : UI_TOP_W - 16;
	float foot = 206;
	struct top_card c = { 0 };
	char s[300];

	ui_screen(UI_TOP);
	ui_clear();
	pol_gradient(0, 0, UI_TOP_W, UI_H, POL_DEEP, POL_LOW);
	/* the band */
	pol_gradient(0, 0, UI_TOP_W, 36, 0x060C20FFu, 0x10204AFFu);
	ui_fill(0, 36, UI_TOP_W, 37, POL_LINE);
	art_draw(10, 2, 32, fo);
	ui_print(g_art ? 48 : 12, 10,
		 fo ? "XI Forever Offline" : "XI on Anything", UI_WHITE);
	if (xi_release[0])
		ui_print_small(UI_TOP_W - 12 - ui_small_width(xi_release), 13,
			       xi_release, POL_PALE);
	if (ui_has_image(TITLE_LOGO))
		/* the logo's rows in the image: the words, then ONLINE */
		ui_image(mid - 128, 44, mid + 128, 44 + 68, TITLE_LOGO, 0, 42,
			 256, 110);
	else
		ui_print(mid - ui_print_width(head) / 2, 68, head, UI_GOLD);
	/* the card */
	if (g_title_page == TITLE_PROFILES)
		sign_in_card(&c);
	else
		page_card(&c, title);
	ui_fill(16, 118, right, 180, 0x00000050u);
	pol_frame(16, 118, right - 16, 62);
	if (c.kind) {
		float w = ui_small_width(c.kind) + 10;

		ui_fill(24, 124, 24 + w, 138, c.colour);
		ui_print_small(29, 125, c.kind, UI_WHITE);
		snprintf(s, sizeof(s), "%s", c.name);
		fit(s, sizeof(s), right - 40 - w);
		ui_print(32 + w, 123, s, UI_WHITE);
	}
	if (c.right[0] && !g_title_me)
		ui_print_small(right - 8 - ui_small_width(c.right), 145,
			       c.right, POL_PALE);
	snprintf(s, sizeof(s), "%s", c.line);
	fit_small(s, sizeof(s),
		  right - 40 -
			  (c.right[0] && !g_title_me ?
				   ui_small_width(c.right) + 8 :
				   0));
	ui_print_small(24, 145, s, POL_PALE);
	snprintf(s, sizeof(s), "%s", c.more);
	fit_small(s, sizeof(s), right - 40);
	ui_print_small(24, 162, s, UI_GREY);
	/* what was said */
	if (doing[0] || g_title_said[0]) {
		u32 tone = doing[0]	    ? UI_WHITE :
			   g_title_good ? 0x5AD28CFFu :
					  BAD_COLOUR;

		foot = title_say(doing[0] ? doing : g_title_said, 182, right,
				 tone, doing[0] ? UI_WHITE : tone);
	}
	title_path(s, sizeof(s), title);
	fit_small(s, sizeof(s), right - 16);
	ui_print_small(16, foot > 212 ? foot + 1 : 216, s, POL_PALE);
}

static void title_draw(const char *doing)
{
	static const char *const keys[] = {
		"A: sign in  Y: versions  X: forget",
		"A: enter  Y: default  B: back",
		"A: open  B: back",
		"Left/Right: change  A: choose  B: back",
		"A: squad  B: back",
		"A: open  B: back",
		"Left/Right: change  A: choose  B: back",
		"Left/Right: change  A: choose  B: back",
		"Left/Right: change  A: choose  B: back",
		"Left/Right: change  A: choose  B: back",
		"Left/Right: change  Y: defaults  B: back",
		"Left/Right: change  B: back",
		"Left/Right: change  A: choose  B: back",
	};
	static const char *const titles[] = {
		"Sign in",
		"Characters",
		"",
		"Create character",
		"Squad",
		"Squad",
		"",
		"New squad mate",
		"Hardcore",
		"Visit a world",
		"Offline server",
		"GM level",
		"Updates",
	};
	const char *title = titles[g_title_page], *hint = keys[g_title_page];
	const char *where = g_profiles[g_profile].label;
	int at = g_title_at, top = g_title_top;

	title_pose();
	switch (g_title_page) {
	case TITLE_PROFILES:
		where = xi_release;
		at = pick_of(g_title_at);
		pick_view(at, &g_title_top);
		top = g_title_top;
		if (g_title_at < g_nprofiles &&
		    !strcmp(g_profiles[g_title_at].server, LOCAL_SERVER))
			hint = "A: play  ZR: visit  SELECT: setup  X: forget";
		else if (g_title_at < g_nprofiles && !other_profile(g_title_at))
			;
		else
			hint = "A: choose  START: quit";
		break;
	case TITLE_MENU:
		title = g_profiles[g_profile].label;
		where = g_profiles[g_profile].server;
		break;
	case TITLE_CHARS:
		if (g_title_deleting) {
			title = "Delete a character";
			hint = "A twice: delete  B: back";
		}
		break;
	case TITLE_SERVER:
		where = g_profiles[g_sv_back].label;
		break;
	case TITLE_UPDATE:
		where = update_app();
		break;
	case TITLE_MATE:
		title = g_mate.name;
		where = g_xchars[g_xchar].name;
		break;
	case TITLE_SQUAD:
	case TITLE_MATE_NEW:
		where = g_xchars[g_xchar].name;
		break;
	case TITLE_VISIT:
		if (g_title_at < g_nvisits)
			hint = "A: play  X: come home  Y: take back";
		else if (g_title_at == g_nvisits + VI_FROM)
			hint = "Left/Right: worlds  A: type  Y: scan";
		break;
	default:
		break;
	}
	title_top(doing, title);
	page_list(title, where, title_rows(), at, top, title_row,
		  "No characters yet.", hint);
	C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
	C3D_RenderTargetClear(g_top, C3D_CLEAR_ALL, 0x000000FF, 0);
	ui_render_top(g_top);
	title_scene();
	ui_render();
	C3D_FrameEnd(0);
}

/* forgets profile k: its line, and its sign-in, the later ones moved up */
static void forget_profile(int k)
{
	char from[64], to[64];

	net_account_path(k, to, sizeof(to));
	remove(to);
	for (int i = k + 1; i < g_nprofiles; ++i) {
		net_account_path(i, from, sizeof(from));
		net_account_path(i - 1, to, sizeof(to));
		rename(from, to);
		g_profiles[i - 1] = g_profiles[i];
	}
	--g_nprofiles;
	net_profiles_save(g_profiles, g_nprofiles);
}

/*
 * Scan QR code: a profile and its sign-in from the code the PC's server
 * window shows (tools/forever_offline_server.py), kept as a new profile
 * and signed in to at once
 */
static int g_title_auto;

static void title_scan(void)
{
	char text[300], user[64], password[64], path[64];
	struct net_profile p;

	g_title_said[0] = 0;
	if (g_nprofiles >= NET_PROFILES) {
		snprintf(g_title_said, sizeof(g_title_said),
			 "No room for another profile: X twice forgets one.");
		return;
	}
	title_draw("Point the outer camera at the code.  B: cancel");
	if (!qr_scan(text, sizeof(text)))
		return;
	if (!net_profile_from_code(text, &p, user, sizeof(user), password,
				   sizeof(password))) {
		snprintf(g_title_said, sizeof(g_title_said),
			 "That is not a sign-in code.");
		return;
	}
	net_account_path(g_nprofiles, path, sizeof(path));
	account_save(path, user, password);
	memset(password, 0, sizeof(password));
	memset(text, 0, sizeof(text));
	g_profiles[g_nprofiles] = p;
	g_title_at = g_nprofiles++;
	net_profiles_save(g_profiles, g_nprofiles);
	log_line("profile %s from a code, for %s\n", p.label, p.server);
	g_title_auto = 1;
}

/* the data set last played with (datadir.h), the player's own file */
#define SET_FILE "sdmc:/3ds/xinet/set.txt"

static void set_log(void)
{
	log_line("data set %s (%d files)\n",
		 data_set_name()[0] ? data_set_name() : "main",
		 data_set_files());
}

/* at the start: the set last played with, so a switch is seldom needed */
static void set_start(void)
{
	char name[32] = { 0 };
	FILE *f = fopen(SET_FILE, "r");

	if (f) {
		if (fgets(name, sizeof(name), f))
			name[strcspn(name, "\r\n")] = 0;
		fclose(f);
	}
	if (!data_set(name))
		log_line("data set %s: no files.txt\n", name);
	set_log();
}

/*
 * Plays with a profile's data set. The models and ui.pak are opened
 * again when it changes, so this runs before any character is drawn.
 * 0, with a message in err, when the card does not have the set.
 */
static int use_set(const char *name, char *err, size_t errn)
{
	FILE *f;

	if (!strcmp(name, data_set_name()))
		return 1;
	if (!data_set(name)) {
		snprintf(err, errn, "No data set %s on the card (%s/sets/%s)",
			 name, DATA_DIR, name);
		return 0;
	}
	f = fopen(SET_FILE, "w");
	if (f) {
		fprintf(f, "%s\n", name);
		fclose(f);
	}
	set_log();
	if (!gear_reopen())
		log_line("gear: not open in this set\n");
	if (g_ui && !ui_reopen(DATA_FILE("ui.pak")))
		log_line("ui: not open in this set\n");
	tags_forget();
	log_line("%lu KB heap free, file %d next\n", heap_free_kb(),
		 next_file());
	return 1;
}

/* 0, with why in err, when the set's data is of another format */
static int set_format_ok(char *err, size_t errn)
{
	int have = data_format();

	if (have == XI_DATA_FORMAT)
		return 1;
	if (have < XI_DATA_FORMAT)
		snprintf(err, errn,
			 "This app needs newer data (format %d, the card's is "
			 "%d). Run the builder on your PC again.",
			 XI_DATA_FORMAT, have);
	else
		snprintf(err, errn,
			 "The card's data is newer than this app (format %d, "
			 "the app reads %d). Update the app.",
			 have, XI_DATA_FORMAT);
	log_line("data format %d, the app reads %d\n", have, XI_DATA_FORMAT);
	return 0;
}

/*
 * Signs in with a profile: its data set, the loader the server names
 * kept, and whether Forever Offline's service answers. 0, with why in
 * err, when it fails.
 */
static int profile_sign_in(struct net_profile *p, int which, char *err,
			   size_t errn)
{
	u64 t;

	if (!use_set(p->set, err, errn) || !set_format_ok(err, errn) ||
	    !net_ready() || !net_signin(&g_login, p, which, err, errn)) {
		if (g_lost)
			snprintf(err, errn, "%s", g_lost_why);
		g_lost = 0;
		return 0;
	}
	if (memcmp(p->loader, g_login.server.loader, sizeof(p->loader))) {
		memcpy(p->loader, g_login.server.loader, sizeof(p->loader));
		net_profiles_save(g_profiles, g_nprofiles);
	}
	t = osGetTime();
	g_xifo = net_xifo_up(&g_login);
	g_xifo_old = g_xifo < 0;
	if (g_xifo_old)
		g_xifo = 0;
	g_xifo_gm = g_xifo && net_xifo_has("gm");
	g_xifo_away = !g_xifo && p->home[0];
	if (g_xifo)
		log_line("Forever Offline's service answers\n");
	else if (g_xifo_away)
		log_line("a visit from %s\n", p->home);
	else
		log_line("no Forever Offline service: %s after %d ms\n",
			 net_xifo_why(), (int)(osGetTime() - t));
	return 1;
}

/* the profile's menu, after signing in: its characters first */
static void title_open_menu(void)
{
	g_title_page = TITLE_MENU;
	g_title_at = g_login.ncharacters ? 0 : 1;
	g_title_top = 0;
}

/* A on a profile: signs in with it and opens its menu */
/* a server on this PC or its home network: 127, 10, 172.16-31, 192.168 */
static int home_network(const char *server)
{
	unsigned int a, b;

	if (sscanf(server, "%u.%u.", &a, &b) != 2)
		return 0;
	return a == 127 || a == 10 || (a == 172 && b >= 16 && b <= 31) ||
	       (a == 192 && b == 168);
}

/*
 * A failed sign-in in the player's words, where the reason is known. A
 * visit's profile is refused once the character came home: the friend's
 * world closed its guest sign-in. A world on the player's own PC that
 * does not answer is not running.
 */
static void sign_in_why(const struct net_profile *p, char *err, size_t n)
{
	char name[16] = "";

	if (p->home[0] && (strstr(err, "login server answered") ||
			   strstr(err, "invalid name or password"))) {
		if (sscanf(p->label, "%15[^@]", name) != 1)
			snprintf(name, sizeof(name), "Your character");
		name[strcspn(name, " ")] = 0;
		snprintf(err, n,
			 "%s is home now: start your world, sign in at home.",
			 name);
	} else if (!p->home[0] && home_network(p->server) &&
		   (strstr(err, "could not connect") ||
		    strstr(err, "did not answer"))) {
		snprintf(
			err, n,
			"No answer: start the world on your PC, then try again.");
	}
}

static void title_sign_in(void)
{
	char doing[80], err[300];
	struct net_profile *p;

	g_profile = g_title_at;
	p = &g_profiles[g_profile];
	snprintf(doing, sizeof(doing), "Signing in to %s...", p->server);
	title_draw(doing);
	g_title_said[0] = 0;
	if (!profile_sign_in(p, g_profile, err, sizeof(err))) {
		log_line("sign-in to %s failed: %s\n", p->server, err);
		sign_in_why(p, err, sizeof(err));
		snprintf(g_title_said, sizeof(g_title_said), "%s", err);
		g_title_next[0] = 0;
		return;
	}
	audio_music(xifo_game() ? XIFO_THEME : 0);
	title_open_menu();
	if (g_xifo_old) {
		snprintf(g_title_said, sizeof(g_title_said), "%s",
			 "Forever Offline's menus need a newer 3DS app.");
	} else if (g_title_next[0]) {
		snprintf(g_title_said, sizeof(g_title_said), "%s",
			 g_title_next);
		g_title_next[0] = 0;
		g_title_good = 1;
	} else if (g_xifo_away) {
		/*
		 * The home PC keeps the character's home copy locked until
		 * Come home, which only the home PC can do.
		 */
		snprintf(g_title_said, sizeof(g_title_said), "%s",
			 "Progress stays here. Come home in this menu, PC on.");
		g_title_good = 1;
	}
}

/*
 * Play offline with the offline server inside this app (net/local.h):
 * starts it, shows what it does until it is ready, and signs in with the
 * offline profile, made the first time.
 */
static void title_offline(void)
{
	char doing[160];
	int k;

	for (k = 0; k < g_nprofiles; ++k)
		if (!strcmp(g_profiles[k].server, LOCAL_SERVER))
			break;
	if (k == g_nprofiles) {
		if (g_nprofiles == NET_PROFILES) {
			snprintf(g_title_said, sizeof(g_title_said), "%s",
				 "Forget a profile to make room for offline.");
			return;
		}
		memset(&g_profiles[k], 0, sizeof(g_profiles[k]));
		snprintf(g_profiles[k].label, sizeof(g_profiles[k].label), "%s",
			 LOCAL_LABEL);
		snprintf(g_profiles[k].server, sizeof(g_profiles[k].server),
			 "%s", LOCAL_SERVER);
		snprintf(g_profiles[k].set, sizeof(g_profiles[k].set), "%s",
			 LOCAL_SET);
		++g_nprofiles;
		net_profiles_save(g_profiles, g_nprofiles);
	}

	if (!net_ready()) {
		snprintf(g_title_said, sizeof(g_title_said), "%s",
			 "The 3DS's network did not start.");
		return;
	}
	if (!local_set_fits(g_profiles[k].set)) {
		snprintf(g_title_said, sizeof(g_title_said), "%s",
			 "Restart the app to play offline with other data.");
		return;
	}
	/*
	 * The servers print to stdout. The bottom screen's console would
	 * show it over the menus.
	 */
	consoleSelect(&g_hidden);
	sv_read();
	{
		char apath[64];

		net_account_path(k, apath, sizeof(apath));
		local_keep_save(apath);
	}
	local_start(g_profiles[k].set, g_sv_step[SV_MATCH] == 0);
	while (local_state() == 0 && aptMainLoop()) {
		snprintf(doing, sizeof(doing), "Offline world: %s",
			 local_status());
		title_draw(doing);
	}
	log_line("offline world: %s\n", local_status());
	if (local_state() < 0) {
		snprintf(g_title_said, sizeof(g_title_said),
			 "The offline world stopped: %s", local_status());
		return;
	}
	g_title_at = k;
	title_sign_in();
}

/*
 * Updates, the profiles page's last row: the channel's latest release
 * (net/update.h), checked when A asks, or at the start when that is
 * turned on. It shows what is new, how much there is to download, and
 * whether the PC builder must run again for the data. A build newer than
 * the latest release counts as up to date.
 */
#define UPDATE_FILE DATA_DIR "/update.txt"
#define NOTE_LINES 400
enum { UP_CHECK, UP_BUILDS, UP_START, UP_THIS, UP_ROWS };
enum { UP_LATEST, UP_DOWNLOAD, UP_BUILDER, UP_CARD, UP_FOUND };
static int g_up_testing, g_up_start; /* the settings in UPDATE_FILE */
static int g_up_checked; /* 1 after a check that worked */
static int g_up_sure; /* A asked once to install */
static struct update_info g_update;
/* the offline card against the release: compared once, then updated */
static struct card_job *g_card_job;
static struct card_plan g_card_plan;
static int g_card_sure; /* A asked once to update the card */
static struct {
	short at, len;
} g_note[NOTE_LINES];
static int g_nnotes;

static void said_good(const char *fmt, ...);

/* this app's file in a release, as update.json names it */
static const char *update_app(void)
{
	if (envIsHomebrew())
		return "3dsx";
#ifdef XI_LOCAL_SERVER
	return strcmp(LOCAL_SERVER, "local") ? "offline-fo" : "offline";
#else
	return "3dsx";
#endif
}

static void update_settings(void)
{
	FILE *f = fopen(UPDATE_FILE, "r");
	char word[16];
	int v;

	while (f && fscanf(f, "%15s %d", word, &v) == 2) {
		if (!strcmp(word, "testing"))
			g_up_testing = v != 0;
		else if (!strcmp(word, "start"))
			g_up_start = v != 0;
	}
	if (f)
		fclose(f);
}

static void update_settings_save(void)
{
	FILE *f = fopen(UPDATE_FILE, "w");

	if (!f)
		return;
	fprintf(f, "testing %d\nstart %d\n", g_up_testing, g_up_start);
	fclose(f);
}

/* whether the release found is newer than this build */
static int update_newer(void)
{
	return g_up_checked && g_update.number > update_number(xi_release);
}

/* libctru's copy of the arguments the Homebrew Launcher started us with */
extern int __system_argc;
extern char **__system_argv;

/* the .3dsx this app runs from */
static const char *app_path(void)
{
	if (__system_argc > 0 && __system_argv[0] &&
	    !strncmp(__system_argv[0], "sdmc:/", 6))
		return __system_argv[0];
	return "sdmc:/3ds/xizone.3dsx";
}

static void install_progress(long long done, long long total)
{
	char s[64];

	snprintf(s, sizeof(s), "Installing %s: %d%%", g_update.release,
		 total > 0 ? (int)(done * 100 / total) : 0);
	title_draw(s);
}

/* the release's card is this app's own offline card */
static int card_ours(void)
{
#ifdef XI_LOCAL_SERVER
	const char *dir = LOCAL_DIR;
	const char *slash = strrchr(dir, '/');

	return g_up_checked && g_update.has_card && g_update.app.card[0] &&
	       slash && !strcmp(slash + 1, g_update.app.card);
#else
	return 0;
#endif
}

static void card_forget(void)
{
	card_free(g_card_job);
	g_card_job = NULL;
	g_card_sure = 0;
}

/* drawn when the number changes: a frame each time would be slower */
static void card_progress(long long done, long long total)
{
	static int last = -1;
	int pct = total > 0 ? (int)(done * 100 / total) : 0;
	char s[64];

	if (done && pct == last)
		return;
	last = pct;
	snprintf(s, sizeof(s), "%s the offline card: %d%%",
		 g_card_job ? "Updating" : "Comparing", pct);
	title_draw(s);
}

/* the card compared with the release; 1, or 0 with a message */
static int card_compare(void)
{
#ifdef XI_LOCAL_SERVER
	char err[200] = "";
	const char *slash = strrchr(LOCAL_DIR, '/');
	char root[64];

	card_forget();
	snprintf(root, sizeof(root), "%.*s", (int)(slash - LOCAL_DIR),
		 LOCAL_DIR);
	card_progress(0, 0);
	g_card_job = card_plan(&g_update.card, root, slash + 1, &g_card_plan,
			       card_progress, err, sizeof(err));
	if (!g_card_job) {
		log_line("card: %s\n", err);
		snprintf(g_title_said, sizeof(g_title_said), "%s", err);
		g_title_good = 0;
		return 0;
	}
	log_line("card: %d files (%lld bytes) to fetch, %d gone, aside %d\n",
		 g_card_plan.files, g_card_plan.bytes, g_card_plan.gone,
		 g_card_plan.save_aside);
	return 1;
#else
	return 0;
#endif
}

/* the card compared and put in place; 1, or 0 with a message */
static int card_update_now(void)
{
	char err[200] = "";

	g_card_sure = 0;
	if (local_started()) {
		snprintf(g_title_said, sizeof(g_title_said),
			 "Restart the app first: the offline world is running.");
		g_title_good = 0;
		return 0;
	}
	if (!g_card_job && !card_compare())
		return 0;
	if (g_card_plan.current)
		return 1;
	card_progress(0, g_card_plan.bytes);
	if (!card_apply(g_card_job, card_progress, err, sizeof(err))) {
		log_line("card: %s\n", err);
		snprintf(g_title_said, sizeof(g_title_said), "%s", err);
		g_title_good = 0;
		card_forget();
		return 0;
	}
	log_line("card: %s put in place\n", g_update.release);
	card_forget();
	card_compare();
	g_local_ok = local_available();
	return 1;
}

/* an update the card's last start left half done, finished */
static void card_at_start(void)
{
#ifdef XI_LOCAL_SERVER
	char err[200] = "";

	if (!card_unfinished(LOCAL_DIR))
		return;
	title_draw("Finishing the offline card's update...");
	if (!card_finish(LOCAL_DIR, err, sizeof(err))) {
		log_line("card: %s\n", err);
		snprintf(g_title_said, sizeof(g_title_said), "%s", err);
		g_title_good = 0;
	}
#endif
}

/*
 * The release found, fetched and installed, its offline card first; 1
 * when the app is to close, so that a CIA starts again as the new version
 */
static int update_install_now(void)
{
	char err[200] = "";
	int cia = !envIsHomebrew();

	g_up_sure = 0;
	if (card_ours()) {
		if (!g_card_job && !card_compare())
			return 0;
		/* moving the save aside is the player's own choice */
		if (g_card_plan.save_aside && !g_card_sure) {
			snprintf(g_title_said, sizeof(g_title_said),
				 "Update the offline card first: it needs a new save.");
			g_title_good = 0;
			return 0;
		}
		if (!card_update_now())
			return 0;
	}
	log_line("update: installing %s from %s\n", g_update.release,
		 g_update.app.url);
	install_progress(0, g_update.app.size);
	if (!update_install(&g_update.app, cia ? NULL : app_path(),
			    install_progress, err, sizeof(err))) {
		log_line("update: %s\n", err);
		snprintf(g_title_said, sizeof(g_title_said), "%s", err);
		g_title_good = 0;
		return 0;
	}
	log_line("update: %s installed\n", g_update.release);
	if (cia) {
		aptSetChainloaderToSelf();
		return 1;
	}
	said_good("%s installed. START closes the app: start it again.",
		  g_update.release);
	return 0;
}

/* the notes in lines that fit a row */
static void wrap_notes(void)
{
	const char *t = g_update.notes;
	float most = LIST_X + LIST_W - 24 - TEXT_X;
	int at = 0, len = (int)strlen(t);

	g_nnotes = 0;
	while (at < len && g_nnotes < NOTE_LINES) {
		int end = at, cut = -1;
		char line[64];

		while (end < len && t[end] != '\n' && end - at < 60) {
			int n = end - at + 1;

			memcpy(line, t + at, (size_t)n);
			line[n] = 0;
			if (ui_print_width(line) > most)
				break;
			if (t[end] == ' ')
				cut = end;
			++end;
		}
		if (end < len && t[end] != '\n' && cut > at)
			end = cut;
		g_note[g_nnotes].at = (short)at;
		g_note[g_nnotes].len = (short)(end - at);
		++g_nnotes;
		at = end;
		if (at < len && (t[at] == '\n' || t[at] == ' '))
			++at;
	}
}

static int update_rows(void)
{
	return UP_ROWS + (g_up_checked ? UP_FOUND + g_nnotes : 0);
}

static void update_row(int k, struct row *r)
{
	k -= UP_ROWS;
	if (k >= UP_FOUND) {
		k -= UP_FOUND;
		snprintf(r->left, sizeof(r->left), "%.*s", g_note[k].len,
			 g_update.notes + g_note[k].at);
		r->colour = UI_GREY;
		return;
	}
	switch (k + UP_ROWS) {
	case UP_CHECK:
		snprintf(r->left, sizeof(r->left), "Check now");
		snprintf(r->right, sizeof(r->right), "%s",
			 !g_up_checked	 ? "" :
			 update_newer() ? "Update found" :
					  "Up to date");
		return;
	case UP_BUILDS:
		snprintf(r->left, sizeof(r->left), "Builds");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_up_testing ? "Testing" : "Stable");
		return;
	case UP_START:
		snprintf(r->left, sizeof(r->left), "Check at start");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_up_start ? "On" : "Off");
		return;
	case UP_THIS:
		snprintf(r->left, sizeof(r->left), "This app");
		snprintf(r->right, sizeof(r->right), "%s",
			 xi_release[0] ? xi_release : "no release");
		r->colour = UI_GREY;
		return;
	default:
		break;
	}
	r->colour = UI_GREY;
	switch (k) {
	case UP_LATEST:
		snprintf(r->left, sizeof(r->left), "Latest");
		snprintf(r->right, sizeof(r->right), "%s", g_update.release);
		break;
	case UP_DOWNLOAD:
		if (g_update.has_app && update_newer()) {
			snprintf(r->left, sizeof(r->left), "Install update");
			r->colour = UI_WHITE;
		} else {
			snprintf(r->left, sizeof(r->left), "Download");
		}
		if (g_update.has_app && g_up_sure)
			snprintf(r->right, sizeof(r->right), "A again: install");
		else if (g_update.has_app)
			snprintf(r->right, sizeof(r->right), "%.1f MB",
				 g_update.app.size / 1048576.0);
		else
			snprintf(r->right, sizeof(r->right), "none for this");
		break;
	case UP_BUILDER:
		snprintf(r->left, sizeof(r->left), "PC builder after");
		snprintf(r->right, sizeof(r->right), "%s",
			 g_update.data != XI_DATA_FORMAT ? "needed" : "not needed");
		if (g_update.data != XI_DATA_FORMAT)
			r->colour = BAD_COLOUR;
		break;
	default:
		snprintf(r->left, sizeof(r->left), "Offline card");
		if (!card_ours()) {
			snprintf(r->right, sizeof(r->right), "%s",
				 g_update.has_card ? "not this app's" : "none");
			break;
		}
		r->colour = UI_WHITE;
		if (!g_card_job)
			snprintf(r->right, sizeof(r->right), "A: compare");
		else if (g_card_plan.current)
			snprintf(r->right, sizeof(r->right), "Up to date");
		else if (g_card_sure)
			snprintf(r->right, sizeof(r->right), "%s",
				 g_card_plan.save_aside ? "A again: new save" :
							  "A again: update");
		else
			snprintf(r->right, sizeof(r->right), "%d files, %.1f MB",
				 g_card_plan.files,
				 g_card_plan.bytes / 1048576.0);
		break;
	}
}

/* the channel asked; what came of it in g_title_said */
static void update_check_now(void)
{
	char err[200] = "";

	g_up_checked = 0;
	g_nnotes = 0;
	title_draw("Checking for updates...");
	if (!net_ready()) {
		g_lost = 0;
		snprintf(g_title_said, sizeof(g_title_said), "%s", g_lost_why);
		g_title_good = 0;
		return;
	}
	if (!update_check(g_up_testing, update_app(), &g_update, err,
			  sizeof(err))) {
		log_line("update check: %s\n", err);
		snprintf(g_title_said, sizeof(g_title_said), "%s", err);
		g_title_good = 0;
		return;
	}
	g_up_checked = 1;
	wrap_notes();
	log_line("update check: %s (%d), this app %s, data %d\n",
		 g_update.release, g_update.number, xi_release, g_update.data);
	if (!update_newer())
		said_good("Up to date: %s is the latest %s build.",
			  g_update.release, g_up_testing ? "testing" : "stable");
	else if (g_update.data != XI_DATA_FORMAT)
		said_good("%s is out. After it, run the builder on your PC.",
			  g_update.release);
	else
		said_good("%s is out.", g_update.release);
}

static int title_update(u32 down)
{
	int row = g_title_at;

	if (down & KEY_A && row == UP_ROWS + UP_DOWNLOAD &&
	    g_update.has_app && update_newer()) {
		if (g_up_sure)
			return update_install_now();
		g_up_sure = 1;
	} else if (down & KEY_B) {
		title_go(TITLE_PROFILES, updates_at());
		g_title_said[0] = 0;
	} else if (down & KEY_A && row == UP_ROWS + UP_CARD && card_ours()) {
		if (!g_card_job) {
			card_compare();
		} else if (g_card_plan.current) {
			said_good("The offline card is %s's.", g_update.release);
		} else if (!g_card_sure) {
			g_card_sure = 1;
			if (g_card_plan.save_aside)
				said_good("A new save starts. Yours stays on the card.");
		} else if (card_update_now()) {
			said_good("The offline card is %s's.%s",
				  g_update.release,
				  update_newer() ? " Now install the app." :
						   "");
		}
	} else if (down & KEY_A && row == UP_CHECK) {
		card_forget();
		update_check_now();
	} else if (down & (KEY_DLEFT | KEY_DRIGHT) && row == UP_BUILDS) {
		g_up_testing = !g_up_testing;
		g_up_checked = 0;
		card_forget();
		g_nnotes = 0;
		update_settings_save();
	} else if (down & (KEY_A | KEY_DLEFT | KEY_DRIGHT) &&
		   row == UP_START) {
		g_up_start = !g_up_start;
		update_settings_save();
	}
	return 0;
}

/* the check at the start, when turned on: once while the app runs */
static void update_at_start(void)
{
	static int done;

	update_settings();
	if (done || !g_up_start)
		return;
	done = 1;
	update_check_now();
	if (g_up_checked && update_newer())
		said_good("%s is out: see Updates.", g_update.release);
	else if (g_up_checked)
		g_title_said[0] = 0;
}

static void visit_direct(int k);

/*
 * the profiles page: 0 to play offline, -1 to go on, -2 to close so that
 * the other offline app starts
 */
static int title_profiles(u32 down)
{
	if (down & KEY_A)
		g_title_good = 0;
#ifdef OTHER_SERVER
	if (down & KEY_A &&
	    (other_profile(g_title_at) ||
	     (g_title_at == g_nprofiles + 3 && other_row())))
		return other_jump() ? -2 : -1;
#endif
	if (down & KEY_A && g_title_at < g_nprofiles &&
	    !strcmp(g_profiles[g_title_at].server, LOCAL_SERVER)) {
		title_offline();
	} else if (down & KEY_A && g_title_at < g_nprofiles) {
		title_sign_in();
	} else if (down & KEY_A && g_title_at == g_nprofiles) {
		struct net_profile p;

		if (g_nprofiles < NET_PROFILES && net_profile_new(&p)) {
			g_profiles[g_nprofiles++] = p;
			net_profiles_save(g_profiles, g_nprofiles);
		}
	} else if (down & KEY_A && g_title_at == updates_at()) {
		title_go(TITLE_UPDATE, 0);
		g_title_said[0] = 0;
	} else if (down & KEY_A && g_title_at == g_nprofiles + 1) {
		title_scan();
	} else if (down & KEY_A && g_title_at == g_nprofiles + 2 &&
		   local_available()) {
		title_offline();
	} else if (down & KEY_A && g_title_at == g_nprofiles + 2) {
		return 0;
	} else if (down & KEY_X && g_title_at < g_nprofiles &&
		   g_nprofiles > 1) {
		if (g_forget == g_title_at) {
			forget_profile(g_title_at);
			g_forget = -1;
			g_title_at = 0;
		} else {
			g_forget = g_title_at;
		}
	} else if (down & KEY_SELECT && g_title_at < g_nprofiles &&
		   !strcmp(g_profiles[g_title_at].server, LOCAL_SERVER)) {
		g_sv_back = g_title_at;
		sv_read();
		sv_db_read();
		cc_pick();
		title_go(TITLE_SERVER, 0);
		g_title_said[0] = 0;
	} else if (down & KEY_ZR && g_title_at < g_nprofiles &&
		   !strcmp(g_profiles[g_title_at].server, LOCAL_SERVER)) {
		visit_direct(g_title_at);
	} else if (down & KEY_Y && g_title_at < g_nprofiles) {
		if (net_profile_versions(&g_profiles[g_title_at]))
			net_profiles_save(g_profiles, g_nprofiles);
	}
	return -1;
}

static int jint(const char *j, const char *key)
{
	long long v;

	return json_int(j, key, &v) ? (int)v : 0;
}

static int word_at(const char *const *words, int n, const char *w)
{
	for (int i = 0; i < n; ++i)
		if (!strcmp(words[i], w))
			return i;
	return 0;
}

static const char *g_xifo_doing;

static void xifo_wait(void)
{
	title_draw(g_xifo_doing);
}

/* xifo() for g_visit_direct, signed with the offline profile's account */
static int xifo_direct(const char *fields, char *err, size_t errn)
{
	char path[64], user[64], pw[64], request[1024];
	int ok;

	g_xreply[0] = 0;
	net_account_path(g_profile, path, sizeof(path));
	if (!account_load(path, user, sizeof(user), pw, sizeof(pw))) {
		snprintf(err, errn, "Play offline once first.");
		return 0;
	}
	xifo_request(request, sizeof(request), user, pw, fields);
	memset(pw, 0, sizeof(pw));
	ok = local_ask(request, g_xreply, sizeof(g_xreply), xifo_wait);
	memset(request, 0, sizeof(request));
	if (!ok) {
		snprintf(err, errn, "Restart the app to visit a world.");
		return 0;
	}
	return xifo_answer(g_xreply, err, errn);
}

/* one request to the service, its answer in g_xreply; 0 with why said */
static int xifo(const char *doing, const char *fields)
{
	char err[200];

	title_draw(doing);
	g_xifo_doing = doing;
	if (g_visit_direct ? xifo_direct(fields, err, sizeof(err)) :
			     net_xifo(&g_login, fields, g_xreply,
				      sizeof(g_xreply), err, sizeof(err)))
		return 1;
	log_line("%s: %s\n", doing, err);
	g_title_good = 0;
	snprintf(g_title_said, sizeof(g_title_said), "%s", err);
	return 0;
}

/* a request answered with the account's characters */
static int xifo_chars_ask(const char *doing, const char *fields)
{
	const char *at = NULL;
	char o[256];

	if (!xifo(doing, fields))
		return 0;
	g_nxchars = 0;
	while (g_nxchars < (int)ARRAY_SIZE(g_xchars) &&
	       json_each(g_xreply, "chars", &at, o, sizeof(o))) {
		struct xchar *c = &g_xchars[g_nxchars++];

		memset(c, 0, sizeof(*c));
		c->id = jint(o, "char");
		c->mode = jint(o, "mode");
		if (c->mode < 0 || c->mode > 4)
			c->mode = 0;
		c->pending = json_true(o, "pending");
		c->gm = jint(o, "gm");
		json_str(o, "name", c->name, sizeof(c->name));
	}
	return 1;
}

static int xifo_chars(void)
{
	return xifo_chars_ask("Reading the characters...",
			      "\"do\":\"chars\"");
}

static u32 job_bits(const char *j, const char *key)
{
	int jobs[24], n = json_ints(j, key, jobs, 24);
	u32 bits = 0;

	for (int i = 0; i < n; ++i)
		if (jobs[i] > 0 && jobs[i] < 32)
			bits |= 1u << jobs[i];
	return bits;
}

static void read_squad(void)
{
	const char *at = NULL;
	char o[512], word[16];

	g_nmates = 0;
	while (g_nmates < MATES &&
	       json_each(g_xreply, "mates", &at, o, sizeof(o))) {
		struct mate *m = &g_mates[g_nmates++];

		memset(m, 0, sizeof(*m));
		m->id = jint(o, "mate");
		json_str(o, "name", m->name, sizeof(m->name));
		m->race = jint(o, "race");
		if (m->race < 1 || m->race > 8)
			m->race = 1;
		m->face = jint(o, "face") & 15;
		m->mjob = jint(o, "mjob");
		m->sjob = jint(o, "sjob");
		m->level = jint(o, "level");
		m->sub = jint(o, "sub");
		m->sub_level = jint(o, "sub_level");
		json_str(o, "role", word, sizeof(word));
		m->role = word_at(g_roles, ARRAY_SIZE(g_roles), word);
		json_str(o, "mode", word, sizeof(word));
		m->mode = word_at(g_modes, ARRAY_SIZE(g_modes), word);
		m->fixed = json_true(o, "look_fixed");
		m->fated = job_bits(o, "fated");
	}
	g_mates_most = jint(g_xreply, "max_mates");
	g_mate_level_top = jint(g_xreply, "new_level");
	g_squad_online = json_true(g_xreply, "online");
	g_jobs_open = job_bits(g_xreply, "unlocked");
}

/* a request about the character picked, which answers with its squad */
static int squad_ask(const char *doing, const char *fmt, ...)
{
	char f[512];
	int n = snprintf(f, sizeof(f), "\"char\":%d,", g_xchars[g_xchar].id);
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(f + n, sizeof(f) - (size_t)n, fmt, ap);
	va_end(ap);
	if (!xifo(doing, f))
		return 0;
	read_squad();
	return 1;
}

/* the mate shown, as the squad just read has it; 0 when it is gone */
static int mate_again(void)
{
	for (int k = 0; k < g_nmates; ++k)
		if (g_mates[k].id == g_mate.id) {
			g_mate = g_mates[k];
			return 1;
		}
	return 0;
}

/* the next job in ok after job, stepping; 0 (none) too when none_ok */
static int next_job(int job, int step, u32 ok, int none_ok)
{
	for (int i = 0; i < 19; ++i) {
		job = (job + step + 19) % 19;
		if ((!job && none_ok) || (job && ok >> job & 1))
			return job;
	}
	return job;
}

static void said_good(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(g_title_said, sizeof(g_title_said), fmt, ap);
	va_end(ap);
	g_title_good = 1;
}

static void title_go(int page, int at)
{
	g_title_page = page;
	g_title_at = at;
	g_title_top = at >= PAGE_ROWS ? at - PAGE_ROWS + 1 : 0;
	g_mate_doomed = -1;
	g_hc_doomed = 0;
	g_visit_doomed = g_visit_force = -1;
}

static void title_xchars(u32 down)
{
	char f[64];

	if (down & KEY_B) {
		title_go(TITLE_MENU, 3);
		return;
	}
	if (!(down & KEY_A) || !g_nxchars)
		return;
	g_xchar = g_title_at;
	snprintf(f, sizeof(f), "\"do\":\"squad\",\"char\":%d",
		 g_xchars[g_xchar].id);
	if (!xifo("Reading the squad...", f))
		return;
	read_squad();
	g_title_said[0] = 0;
	if (g_squad_online)
		said_good("%s is in the world: changes wait until it logs out.",
			  g_xchars[g_xchar].name);
	title_go(TITLE_SQUAD, 0);
}

static void title_gm(u32 down)
{
	int dir = down & KEY_DLEFT ? -1 : down & KEY_DRIGHT ? 1 : 0;
	const struct xchar *c = &g_xchars[g_title_at];
	char f[80];
	int level;

	if (down & KEY_B) {
		g_title_said[0] = 0;
		title_go(TITLE_MENU, MENU_GM);
		return;
	}
	if (!dir || g_title_at >= g_nxchars)
		return;
	level = gm_step(c->gm, dir);
	if (level == c->gm)
		return;
	snprintf(f, sizeof(f), "\"do\":\"gm_set\",\"char\":%d,\"level\":%d",
		 c->id, level);
	if (!xifo_chars_ask("Saving...", f))
		return;
	if (g_title_at >= g_nxchars)
		g_title_at = 0;
	said_good("Saved on the PC.");
}

static void title_squad(u32 down)
{
	if (down & KEY_B) {
		title_go(TITLE_XCHARS, g_xchar);
		return;
	}
	if (!(down & KEY_A))
		return;
	g_title_said[0] = 0;
	if (g_title_at < g_nmates) {
		g_mate = g_mates[g_title_at];
		title_go(TITLE_MATE, 0);
		return;
	}
	g_nm_name[0] = 0;
	g_nm_job = next_job(0, 1, g_jobs_open, 0);
	g_nm_level = g_mate_level_top > 0 ? g_mate_level_top : 1;
	title_go(TITLE_MATE_NEW, 0);
}

/* Left and Right on a mate's page: its choices, kept until saved */
static void mate_change(int step)
{
	struct mate *m = &g_mate;
	u32 ok = g_jobs_open | m->fated;

	switch (g_title_at) {
	case MATE_MJOB:
		m->mjob = next_job(m->mjob, step, ok, 0);
		break;
	case MATE_SJOB:
		m->sjob = next_job(m->sjob, step, ok & ~(1u << m->mjob), 1);
		break;
	case MATE_ROLE:
		m->role = (m->role + step + 5) % 5;
		break;
	case MATE_MODE:
		m->mode = (m->mode + step + 3) % 3;
		break;
	case MATE_RACE:
		if (!m->fixed)
			m->race = (m->race - 1 + 8 + step) % 8 + 1;
		break;
	case MATE_FACE:
		if (!m->fixed)
			m->face = (m->face + 16 + step) % 16;
		break;
	default:
		break;
	}
}

/* A on a mate's page, on a row that asks the service */
static void mate_do(void)
{
	struct mate m = g_mate;
	char name[16], quoted[24];

	switch (g_title_at) {
	case MATE_SAVE:
		if (!squad_ask(
			    "Saving...",
			    "\"do\":\"mate_jobs\",\"mate\":%d,\"mjob\":%d,\"sjob\":%d",
			    m.id, m.mjob, m.sjob) ||
		    !squad_ask(
			    "Saving...",
			    "\"do\":\"mate_behavior\",\"mate\":%d,\"role\":\"%s\",\"mode\":\"%s\"",
			    m.id, g_roles[m.role], g_modes[m.mode]))
			return;
		said_good("%s's jobs, role and mode are saved.", m.name);
		break;
	case MATE_LOOK:
		if (m.fixed)
			return;
		if (g_mate_doomed != MATE_LOOK) {
			g_mate_doomed = MATE_LOOK;
			return;
		}
		if (!squad_ask(
			    "Saving...",
			    "\"do\":\"mate_look\",\"mate\":%d,\"race\":%d,\"face\":%d",
			    m.id, m.race, m.face))
			return;
		said_good("%s's look is set.", m.name);
		break;
	case MATE_RENAME:
		snprintf(name, sizeof(name), "%s", m.name);
		if (!type_name(name, sizeof(name)))
			return;
		json_string(quoted, sizeof(quoted), name);
		if (!squad_ask("Saving...",
			       "\"do\":\"mate_rename\",\"mate\":%d,\"name\":%s",
			       m.id, quoted))
			return;
		said_good("%s is now %s.", m.name, name);
		break;
	case MATE_DELETE:
		if (g_mate_doomed != MATE_DELETE) {
			g_mate_doomed = MATE_DELETE;
			return;
		}
		if (!squad_ask("Deleting...",
			       "\"do\":\"mate_delete\",\"mate\":%d", m.id))
			return;
		said_good("%s left the squad.", m.name);
		title_go(TITLE_SQUAD, 0);
		return;
	default:
		return;
	}
	g_mate_doomed = -1;
	if (!mate_again())
		title_go(TITLE_SQUAD, 0);
}

static void title_mate(u32 down)
{
	if (down & KEY_B) {
		int k = 0;

		for (int i = 0; i < g_nmates; ++i)
			if (g_mates[i].id == g_mate.id)
				k = i;
		title_go(TITLE_SQUAD, k);
	} else if (down & (KEY_DLEFT | KEY_DRIGHT)) {
		mate_change(down & KEY_DLEFT ? -1 : 1);
	} else if (down & KEY_A) {
		g_title_said[0] = 0;
		mate_do();
	}
}

static void title_mate_new(u32 down)
{
	char quoted[24];
	int step = down & KEY_DLEFT ? -1 : 1;
	int top = g_mate_level_top > 0 ? g_mate_level_top : 1;

	if (down & KEY_B) {
		title_go(TITLE_SQUAD, g_nmates);
	} else if (down & (KEY_DLEFT | KEY_DRIGHT) && g_title_at == NM_JOB) {
		g_nm_job = next_job(g_nm_job, step, g_jobs_open, 0);
	} else if (down & (KEY_DLEFT | KEY_DRIGHT) && g_title_at == NM_LEVEL) {
		g_nm_level = (g_nm_level - 1 + top + step) % top + 1;
	} else if (down & KEY_A && g_title_at == NM_NAME) {
		g_title_said[0] = 0;
		type_name(g_nm_name, sizeof(g_nm_name));
	} else if (down & KEY_A && g_title_at == NM_GO) {
		g_title_good = 0;
		if (!g_nm_name[0]) {
			snprintf(g_title_said, sizeof(g_title_said),
				 "Type a name first.");
			return;
		}
		json_string(quoted, sizeof(quoted), g_nm_name);
		if (!squad_ask(
			    "Making the squad mate...",
			    "\"do\":\"mate_new\",\"name\":%s,\"job\":%d,\"level\":%d",
			    quoted, g_nm_job, g_nm_level))
			return;
		said_good("%s joined the squad.", g_nm_name);
		title_go(TITLE_SQUAD, 0);
		for (int k = 0; k < g_nmates; ++k)
			if (!strcmp(g_mates[k].name, g_nm_name))
				title_go(TITLE_SQUAD, k);
	}
}

static void hc_read(void)
{
	const char *at = NULL;
	char o[512];

	g_nhcs = 0;
	if (!xifo("Reading the Hardcore characters...", "\"do\":\"hc_list\""))
		return;
	while (g_nhcs < (int)ARRAY_SIZE(g_hcs) &&
	       json_each(g_xreply, "hardcore", &at, o, sizeof(o))) {
		struct hc_char *c = &g_hcs[g_nhcs++];

		memset(c, 0, sizeof(*c));
		json_str(o, "name", c->name, sizeof(c->name));
		json_str(o, "mode", c->mode, sizeof(c->mode));
		json_str(o, "job", c->job, sizeof(c->job));
		json_str(o, "survived", c->survived, sizeof(c->survived));
		c->level = jint(o, "level");
		c->dead = json_true(o, "dead");
	}
}

/* Begin: a Randomized character made now, or a name marked for a mode */
static void hardcore_go(void)
{
	char quoted[24], name[16], race[16], nation[16], err[300];

	g_title_good = 0;
	if (!g_hc_name[0]) {
		snprintf(g_title_said, sizeof(g_title_said),
			 "Type a name first.");
		return;
	}
	/* Steel and Silver are not modes to pick by accident */
	if ((g_hc_mode == 2 || g_hc_mode == 3) && !g_hc_doomed) {
		g_hc_doomed = 1;
		return;
	}
	g_hc_doomed = 0;
	json_string(quoted, sizeof(quoted), g_hc_name);
	/* the server keeps perma only for Randomized and plus only for Era */
	snprintf(err, sizeof(err),
		 "\"do\":\"hc_create\",\"mode\":%d,\"name\":%s,%s", g_hc_mode,
		 quoted,
		 g_hc_perma ? "\"perma\":true,\"plus\":true" :
			      "\"perma\":false");
	if (!xifo("Asking Fate...", err))
		return;
	json_str(g_xreply, "name", name, sizeof(name));
	if (json_true(g_xreply, "made")) {
		json_str(g_xreply, "race", race, sizeof(race));
		json_str(g_xreply, "nation", nation, sizeof(nation));
		log_line("Randomized %s: %s, %s\n", name, race, nation);
		title_draw("Reading the characters again...");
		if (!net_signin_again(&g_login, err, sizeof(err)))
			log_line("not signed in again: %s\n", err);
		said_good("Fate made %s: %s, from %s.", name, race, nation);
	} else {
		said_good(
			jint(g_xreply, "char") ?
				"%s becomes %s at its next login." :
				"%s becomes %s at its first login: make it with Create character.",
			name, g_hc_modes[g_hc_mode]);
	}
	g_hc_name[0] = 0;
	hc_read();
}

static void title_hardcore(u32 down)
{
	int step = down & KEY_DLEFT ? -1 : 1;

	if (down & (KEY_DLEFT | KEY_DRIGHT))
		g_hc_doomed = 0;
	if (down & KEY_B) {
		title_go(TITLE_MENU, 4);
	} else if (down & (KEY_DLEFT | KEY_DRIGHT) && g_title_at == HC_MODE) {
		do
			g_hc_mode =
				(g_hc_mode - 1 + HC_ERA + step) % HC_ERA + 1;
		while (!g_hc_modes[g_hc_mode][0]);
		g_hc_perma = 0;
	} else if (down & (KEY_DLEFT | KEY_DRIGHT) && g_title_at == HC_PERMA &&
		   (g_hc_mode == 4 || g_hc_mode == HC_ERA)) {
		g_hc_perma = !g_hc_perma;
	} else if (down & KEY_A && g_title_at == HC_NAME) {
		g_title_said[0] = 0;
		type_name(g_hc_name, sizeof(g_hc_name));
	} else if (down & KEY_A && g_title_at == HC_GO) {
		hardcore_go();
	}
}

static int visit_read(void)
{
	const char *at = NULL;
	char o[512];

	if (!xifo("Reading the visits...", "\"do\":\"visits\""))
		return 0;
	g_nvisits = 0;
	while (g_nvisits < (int)ARRAY_SIZE(g_visits) &&
	       json_each(g_xreply, "visits", &at, o, sizeof(o))) {
		struct visit *v = &g_visits[g_nvisits++];

		memset(v, 0, sizeof(*v));
		v->id = jint(o, "char");
		v->arrived = json_true(o, "arrived");
		v->take_back = json_true(o, "take_back");
		json_str(o, "name", v->name, sizeof(v->name));
		json_str(o, "world", v->world, sizeof(v->world));
		json_str(o, "address", v->address, sizeof(v->address));
		json_str(o, "login", v->login, sizeof(v->login));
		json_str(o, "password", v->password, sizeof(v->password));
		json_str(o, "fingerprint", v->pin, sizeof(v->pin));
	}
	at = NULL;
	g_nfriends = 0;
	while (g_nfriends < (int)ARRAY_SIZE(g_friends) &&
	       json_each(g_xreply, "friends", &at, o, sizeof(o)))
		json_str(o, "name", g_friends[g_nfriends++],
			 sizeof(g_friends[0]));
	at = NULL;
	g_nworlds = 0;
	while (g_nworlds < (int)ARRAY_SIZE(g_worlds) &&
	       json_each(g_xreply, "worlds", &at, o, sizeof(o))) {
		json_str(o, "name", g_worlds[g_nworlds].name,
			 sizeof(g_worlds[0].name));
		json_str(o, "state", g_worlds[g_nworlds].state,
			 sizeof(g_worlds[0].state));
		g_worlds[g_nworlds++].up = json_true(o, "up");
	}
	if (g_vi_from > vi_code_at())
		g_vi_from = vi_code_at();
	if (g_vi_char >= g_nxchars)
		g_vi_char = 0;
	memset(o, 0, sizeof(o));
	return 1;
}

/* the profile a visit plays with: "<character> @ <world>" */
static int visit_profile(const struct visit *v)
{
	char label[sizeof(g_profiles[0].label)];

	snprintf(label, sizeof(label), "%.15s @ %.13s", v->name, v->world);
	for (int k = 0; k < g_nprofiles; ++k)
		if (!strcmp(g_profiles[k].label, label))
			return k;
	return -1;
}

/*
 * Plays a visit: a profile for the friend's world, with the home
 * profile's versions and data set and the guest sign-in the host gave,
 * signed in to at once
 */
static void visit_play(const struct visit *v)
{
	struct net_profile p = g_profiles[g_profile];
	char path[64];
	int k = visit_profile(v);

	if (!v->arrived) {
		snprintf(g_title_said, sizeof(g_title_said),
			 "%s has not arrived there yet.", v->name);
		return;
	}
	if (k < 0 && g_nprofiles >= NET_PROFILES) {
		snprintf(g_title_said, sizeof(g_title_said),
			 "No room for another profile: X twice forgets one.");
		return;
	}
	if (k < 0)
		k = g_nprofiles++;
	snprintf(p.label, sizeof(p.label), "%.15s @ %.13s", v->name, v->world);
	snprintf(p.server, sizeof(p.server), "%s", v->address);
	snprintf(p.pin, sizeof(p.pin), "%s", v->pin);
	/* a visit from a visit still has the first world as its home */
	if (!p.home[0])
		snprintf(p.home, sizeof(p.home), "%s",
			 g_profiles[g_profile].server);
	p.character = 0;
	g_profiles[k] = p;
	net_account_path(k, path, sizeof(path));
	account_save(path, v->login, v->password);
	for (int i = 0; i < g_nxchars; ++i)
		if (g_xchars[i].id == v->id)
			visit_note(v->login, p.home, g_xchars[i].name,
				   (u32)v->id);
	net_profiles_save(g_profiles, g_nprofiles);
	log_line("profile %s for a visit, at %s\n", p.label, p.server);
	g_visit_direct = 0;
	g_title_page = TITLE_PROFILES;
	g_title_at = k;
	g_title_top = k >= PAGE_ROWS ? k - PAGE_ROWS + 1 : 0;
	g_title_auto = 1;
}

/*
 * A visit over: its profile is forgotten, and the character is listed
 * again, which takes a new sign-in (net_signin_again)
 */
static void visit_over(const struct visit *v)
{
	char err[300];
	int k = visit_profile(v);

	if (k >= 0) {
		forget_profile(k);
		if (k < g_profile)
			--g_profile;
	}
	title_draw("Reading the characters again...");
	if (!g_visit_direct && !net_signin_again(&g_login, err, sizeof(err)))
		log_line("not signed in again: %s\n", err);
	xifo_chars();
	visit_read();
	title_go(TITLE_VISIT, 0);
	said_good("%s is home.", v->name);
}

/* an invite code on the system keyboard: a long one or a short one */
static int type_code(void)
{
	SwkbdState kb;
	char typed[sizeof(g_vi_code)];

	swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, (int)sizeof(typed) - 1);
	swkbdSetHintText(&kb, "XIFO1-... or a short code");
	swkbdSetInitialText(&kb, g_vi_code);
	g_touch_held = 1;
	if (swkbdInputText(&kb, typed, sizeof(typed)) != SWKBD_BUTTON_CONFIRM)
		return 0;
	snprintf(g_vi_code, sizeof(g_vi_code), "%s", typed);
	return g_vi_code[0] != 0;
}

static void visit_type_code(void)
{
	if (type_code())
		g_vi_from = vi_code_at();
}

/*
 * Co-op's Join, in game: a code typed or scanned, then a logout. The
 * sign-in menu signs in again and opens Visit a world with it, as a
 * visit starts from there.
 */
static void co_join(int scan)
{
	char text[sizeof(g_vi_code)];

	if (!g_net || !g_zone.logged_in || g_logout_ms)
		return;
	if (scan) {
		if (!qr_scan(text, sizeof(text)) || !text[0]) {
			show_main();
			return;
		}
		snprintf(g_vi_code, sizeof(g_vi_code), "%s", text);
	} else if (!type_code()) {
		return;
	}
	g_join_next = 1;
	g_join_char = g_login.character;
	xi_zone_logout(&g_zone);
	g_logout_ms = osGetTime();
	log_line("logging out to visit a world\n");
	say_long("Logging out, then Visit a world. Move to cancel.");
	show_main();
}

/* after Co-op's Join: signed in again, the Visit page with the code */
static void join_visit(void)
{
	g_title_at = g_profile;
	title_sign_in();
	if (g_title_page != TITLE_MENU || !g_xifo || !xifo_chars() ||
	    !visit_read())
		return;
	g_vi_from = vi_code_at();
	for (int k = 0; k < g_nxchars; ++k)
		if ((u32)g_xchars[k].id == g_join_char)
			g_vi_char = k;
	title_go(TITLE_VISIT, g_nvisits + VI_GO);
}

/*
 * Travel: the service packs the character and hands it to the friend's
 * world. An open world may ask for a visiting name or its password.
 */
static void visit_travel(void)
{
	char f[700], code[300], pw[64] = "", q[140], alias[16] = "", word[16];
	const char *v;
	struct visit got;
	int n;

	if (!g_nxchars)
		return;
	if (g_vi_from >= vi_code_at() && !g_vi_code[0]) {
		snprintf(g_title_said, sizeof(g_title_said),
			 "Type or scan your friend's invite first.");
		return;
	}
	if (g_vi_from >= g_nfriends && g_vi_from < vi_code_at() &&
	    !g_worlds[g_vi_from - g_nfriends].up) {
		snprintf(g_title_said, sizeof(g_title_said), "%s: %s.",
			 g_worlds[g_vi_from - g_nfriends].name,
			 g_worlds[g_vi_from - g_nfriends].state);
		return;
	}
	for (int tries = 0;; ++tries) {
		n = snprintf(f, sizeof(f), "\"do\":\"visit_start\",\"char\":%d",
			     g_xchars[g_vi_char].id);
		if (g_vi_from < g_nfriends) {
			n += snprintf(f + n, sizeof(f) - (size_t)n,
				      ",\"friend\":%d", g_vi_from);
		} else if (g_vi_from < vi_code_at()) {
			n += snprintf(f + n, sizeof(f) - (size_t)n,
				      ",\"world\":%d", g_vi_from - g_nfriends);
		} else {
			json_string(code, sizeof(code), g_vi_code);
			n += snprintf(f + n, sizeof(f) - (size_t)n,
				      ",\"code\":%s", code);
		}
		if (alias[0])
			n += snprintf(f + n, sizeof(f) - (size_t)n,
				      ",\"alias\":\"%s\"", alias);
		if (pw[0]) {
			json_string(q, sizeof(q), pw);
			snprintf(f + n, sizeof(f) - (size_t)n,
				 ",\"world_password\":%s", q);
		}
		if (xifo("Travelling: up to a minute...", f))
			break;
		word[0] = 0;
		json_str(g_xreply, "code", word, sizeof(word));
		if (tries > 2)
			return;
		if (!strcmp(word, "name") && type_name(alias, sizeof(alias)))
			continue;
		if (!strcmp(word, "password") &&
		    type_text("The world's password", pw, sizeof(pw)))
			continue;
		return;
	}
	memset(pw, 0, sizeof(pw));
	memset(q, 0, sizeof(q));
	v = json_find(g_xreply, "visit");
	memset(&got, 0, sizeof(got));
	if (v) {
		got.arrived = json_true(v, "arrived");
		json_str(v, "name", got.name, sizeof(got.name));
		json_str(v, "world", got.world, sizeof(got.world));
		json_str(v, "address", got.address, sizeof(got.address));
		json_str(v, "login", got.login, sizeof(got.login));
		json_str(v, "password", got.password, sizeof(got.password));
		json_str(v, "fingerprint", got.pin, sizeof(got.pin));
	}
	said_good("%s has arrived in %s.", got.name, got.world);
	got.id = g_xchars[g_vi_char].id;
	visit_play(&got);
	memset(&got, 0, sizeof(got));
}

static void visit_come_home(int k)
{
	struct visit v = g_visits[k];
	char f[96], word[16] = "";

	snprintf(f, sizeof(f), "\"do\":\"visit_home\",\"char\":%d%s", v.id,
		 g_visit_force == k ? ",\"force\":true" : "");
	g_visit_force = -1;
	if (!xifo("Coming home: up to a minute...", f)) {
		json_str(g_xreply, "code", word, sizeof(word));
		if (!strcmp(word, "holdings")) {
			g_visit_force = k;
			snprintf(g_title_said + strlen(g_title_said),
				 sizeof(g_title_said) - strlen(g_title_said),
				 " X again: come home without them.");
		}
		return;
	}
	visit_over(&v);
}

/* the card's profile a visit's profile came from, or -1 */
static int home_profile(const struct net_profile *visit)
{
	for (int k = 0; k < g_nprofiles; ++k)
		if (!g_profiles[k].home[0] &&
		    !strcmp(g_profiles[k].server, visit->home))
			return k;
	return -1;
}

/*
 * Come home from a visit's profile, without its home profile: the home
 * PC's service brings the character back, as Visit a world's X does
 * there. The character is found by the guest sign-in this profile
 * keeps. Then this profile is forgotten and the home one signed in to.
 */
static void visit_go_home(void)
{
	char path[64], user[64], pw[64], guest[64], gpw[64], err[200];
	char f[96], o[512], login[32], name[16] = "", word[16] = "";
	const char *at = NULL;
	int h = home_profile(&g_profiles[g_profile]), id = -1, up;
	uint32_t ip = 0;

	g_title_good = 0;
	if (h < 0) {
		snprintf(g_title_said, sizeof(g_title_said),
			 "This visit's home profile is not on this 3DS.");
		return;
	}
	title_draw("Looking for your PC...");
	up = net_xifo_home_up(g_profiles[h].server, &ip);
	if (up <= 0) {
		snprintf(
			g_title_said, sizeof(g_title_said), "%s",
			up < 0 ?
				"Forever Offline's menus need a newer 3DS app." :
				"Your PC isn't answering: turn it on and press PLAY.");
		return;
	}
	net_account_path(h, path, sizeof(path));
	net_account_path(g_profile, o, sizeof(o));
	if (!account_load(path, user, sizeof(user), pw, sizeof(pw)) ||
	    !account_load(o, guest, sizeof(guest), gpw, sizeof(gpw))) {
		snprintf(g_title_said, sizeof(g_title_said),
			 "Sign in to your home profile once, then try again.");
		return;
	}
	memset(gpw, 0, sizeof(gpw));
	title_draw("Asking your PC...");
	if (!net_xifo_at(ip, user, pw, "\"do\":\"visits\"", g_xreply,
			 sizeof(g_xreply), err, sizeof(err))) {
		snprintf(g_title_said, sizeof(g_title_said), "%s", err);
		memset(pw, 0, sizeof(pw));
		return;
	}
	while (id < 0 && json_each(g_xreply, "visits", &at, o, sizeof(o))) {
		json_str(o, "login", login, sizeof(login));
		json_str(o, "name", name, sizeof(name));
		if (!strcmp(login, guest))
			id = jint(o, "char");
	}
	if (id < 0) {
		memset(pw, 0, sizeof(pw));
		snprintf(g_title_said, sizeof(g_title_said),
			 "Your PC has no visit for this profile.");
		return;
	}
	snprintf(f, sizeof(f), "\"do\":\"visit_home\",\"char\":%d%s", id,
		 g_home_force ? ",\"force\":true" : "");
	title_draw("Coming home: up to a minute...");
	if (!net_xifo_at(ip, user, pw, f, g_xreply, sizeof(g_xreply), err,
			 sizeof(err))) {
		memset(pw, 0, sizeof(pw));
		snprintf(g_title_said, sizeof(g_title_said), "%s", err);
		json_str(g_xreply, "code", word, sizeof(word));
		g_home_force = !strcmp(word, "holdings");
		return;
	}
	memset(pw, 0, sizeof(pw));
	g_home_force = 0;
	log_line("%s home from %s\n", name, g_profiles[g_profile].label);
	forget_profile(g_profile);
	if (h > g_profile)
		--h;
	g_profile = h;
	snprintf(g_title_next, sizeof(g_title_next), "%s is home.", name);
	g_title_page = TITLE_PROFILES;
	g_title_at = h;
	g_title_top = h >= PAGE_ROWS ? h - PAGE_ROWS + 1 : 0;
	g_title_auto = 1;
}

/* Y twice: back as the character was before, or its last copy */
static void visit_take_back(int k)
{
	struct visit v = g_visits[k];
	char f[96];

	if (g_visit_doomed != k) {
		g_visit_doomed = k;
		return;
	}
	g_visit_doomed = -1;
	snprintf(f, sizeof(f), "\"do\":\"%s\",\"char\":%d",
		 v.arrived ? "visit_take_back" : "visit_cancel", v.id);
	if (!xifo("Taking back...", f))
		return;
	visit_over(&v);
}

/*
 * ZR on the offline profile: Visit a world with no world started here. Once
 * that world runs it holds the database, and a visit goes through it.
 */
static void visit_direct(int k)
{
	g_title_good = 0;
	if (local_started()) {
		snprintf(g_title_said, sizeof(g_title_said), "%s",
			 "Restart the app to visit a world.");
		return;
	}
	if (!net_ready()) {
		snprintf(g_title_said, sizeof(g_title_said), "%s",
			 "The 3DS's network did not start.");
		return;
	}
	g_title_said[0] = 0;
	g_profile = k;
	g_visit_direct = 1;
	if (xifo_chars() && visit_read()) {
		title_go(TITLE_VISIT, g_nvisits + VI_GO);
		return;
	}
	g_visit_direct = 0;
}

static void title_visit(u32 down)
{
	int k = g_title_at - g_nvisits, step = down & KEY_DLEFT ? -1 : 1;
	char text[sizeof(g_vi_code)];

	if (down & KEY_B && g_visit_direct) {
		g_visit_direct = 0;
		title_go(TITLE_PROFILES, g_profile);
		return;
	}
	if (down & KEY_B) {
		title_go(TITLE_MENU, 5);
		return;
	}
	if (k < 0) {
		if (down & KEY_A)
			visit_play(&g_visits[g_title_at]);
		else if (down & KEY_X)
			visit_come_home(g_title_at);
		else if (down & KEY_Y)
			visit_take_back(g_title_at);
		return;
	}
	if (down & (KEY_DLEFT | KEY_DRIGHT)) {
		if (k == VI_FROM)
			g_vi_from = (g_vi_from + step + vi_code_at() + 1) %
				    (vi_code_at() + 1);
		else if (k == VI_CHAR && g_nxchars)
			g_vi_char = (g_vi_char + step + g_nxchars) % g_nxchars;
	} else if (k == VI_FROM && down & KEY_A) {
		visit_type_code();
	} else if (k == VI_FROM && down & KEY_Y) {
		title_draw("Point the outer camera at the invite.  B: cancel");
		if (qr_scan(text, sizeof(text))) {
			snprintf(g_vi_code, sizeof(g_vi_code), "%s", text);
			g_vi_from = vi_code_at();
		}
	} else if (k == VI_GO && down & KEY_A) {
		g_title_said[0] = 0;
		visit_travel();
	}
}

/*
 * The copy rows: which saved character, replace, merge or new, and A
 * twice to copy it onto the character chosen above, or as a new one on
 * its account. The report also goes to
 * the folder's last_import.txt.
 */
static void title_server_copy(u32 down, int row, int dir)
{
	int id = g_svc[g_sv_char].id;
	const char *name = "";

	if (row == SV_COPY_FROM && dir && g_cc_n) {
		g_cc_at = (g_cc_at + g_cc_n + dir) % g_cc_n;
		cc_pick();
	} else if (row == SV_COPY_HOW && (dir || down & KEY_A)) {
		g_cc_how = (g_cc_how + 3 + (dir ? dir : 1)) % 3;
	} else if (row == SV_COPY_GO && down & KEY_A && g_cc_n) {
		if (!g_cc_ask) {
			g_cc_ask = 1;
			return;
		}
		g_cc_ask = 0;
		title_draw("Copying...");
		id = charcopy_import(g_cc_names[g_cc_at], id, g_cc_how,
				     g_title_said, sizeof(g_title_said));
		g_title_good = id != 0;
		sv_db_read();
		for (int k = 0; k < g_sv_nchars; ++k)
			if (g_svc[k].id == id)
				name = g_svc[k].name;
		if (name[0])
			hotbar_copy_in(g_cc_names[g_cc_at], name, (u32)id,
				       g_cc_how, g_title_said,
				       sizeof(g_title_said));
		cc_pick();
	}
}

/* a database row changed: left or right steps its value, A clears */
static void title_server_db(u32 down, int row)
{
	struct sv_char *c = &g_svc[g_sv_char];
	int dir = down & KEY_DLEFT ? -1 : down & KEY_DRIGHT ? 1 : 0;
	long levels[ARRAY_SIZE(g_sv_levels)];

	g_sv_ah_ask &= row == SV_AH;
	g_cc_ask &= row == SV_COPY_GO;
	if (row >= SV_COPY_FROM) {
		title_server_copy(down, row, dir);
		return;
	}
	if (row == SV_GIL && dir) {
		int i = sv_step_of(g_sv_gils, ARRAY_SIZE(g_sv_gils), c->gil,
				   dir);

		sv_gil_set(c, g_sv_gils[i]);
	} else if (row == SV_LEVEL && dir) {
		for (size_t i = 0; i < ARRAY_SIZE(levels); ++i)
			levels[i] = g_sv_levels[i];
		sv_level_set(c,
			     (int)levels[sv_step_of(levels, ARRAY_SIZE(levels),
						    c->level, dir)]);
	} else if (row == SV_JOBS && down & KEY_A) {
		sv_jobs_set(c);
	} else if (row == SV_GM && dir) {
		sv_gm_set(c, gm_step(c->gm, dir));
	} else if (row == SV_ITEM && dir) {
		g_sv_item = (g_sv_item + (int)ARRAY_SIZE(g_sv_items) + dir) %
			    (int)ARRAY_SIZE(g_sv_items);
		return;
	} else if (row == SV_ITEM && down & KEY_A) {
		g_title_good = sv_item_give(c, g_sv_items[g_sv_item].id);
		snprintf(g_title_said, sizeof(g_title_said), "%s",
			 g_title_good ? "Item added." : "No room in the bag.");
		return;
	} else if (row == SV_AH && down & KEY_A) {
		if (!g_sv_ah_ask) {
			g_sv_ah_ask = 1;
			return;
		}
		if (local_sql("DELETE FROM auction_house", NULL, NULL))
			g_sv_ah = 0;
		g_sv_ah_ask = 0;
	} else {
		return;
	}
	g_title_good = 1;
	snprintf(g_title_said, sizeof(g_title_said), "Saved in the database.");
}

static void title_server(u32 down)
{
	int k = g_title_at;

	if (down & KEY_B) {
		title_go(TITLE_PROFILES, g_sv_back);
		g_title_said[0] = 0;
		return;
	}
	if (down & (KEY_DLEFT | KEY_DRIGHT | KEY_A) && k < SV_COUNT) {
		int n = sv_steps(k);

		g_sv_step[k] =
			(g_sv_step[k] + n + (down & KEY_DLEFT ? -1 : 1)) % n;
	} else if (down & (KEY_Y | KEY_A) && k == sv_defaults()) {
		memset(g_sv_step, 0, sizeof(g_sv_step));
	} else if (k > SV_COUNT && k < sv_defaults()) {
		title_server_db(down, k - SV_COUNT);
		return;
	} else if (k == SV_COUNT && k < sv_defaults() &&
		   down & (KEY_DLEFT | KEY_DRIGHT)) {
		g_sv_char = (g_sv_char + g_sv_nchars +
			     (down & KEY_DLEFT ? -1 : 1)) %
			    g_sv_nchars;
		return;
	} else if (down & KEY_Y) {
		memset(g_sv_step, 0, sizeof(g_sv_step));
	} else {
		return;
	}
	sv_write();
	g_title_good = 1;
	snprintf(g_title_said, sizeof(g_title_said), "%s",
		 local_started() ? "Restart the app for these to apply." :
				   "Applied when the world starts.");
}

static void title_xifo(u32 down)
{
	switch (g_title_page) {
	case TITLE_XCHARS:
		title_xchars(down);
		break;
	case TITLE_SQUAD:
		title_squad(down);
		break;
	case TITLE_MATE:
		title_mate(down);
		break;
	case TITLE_MATE_NEW:
		title_mate_new(down);
		break;
	case TITLE_VISIT:
		title_visit(down);
		break;
	case TITLE_SERVER:
		title_server(down);
		break;
	case TITLE_GM:
		title_gm(down);
		break;
	default:
		title_hardcore(down);
		break;
	}
}

static void title_menu(u32 down)
{
	if (down & KEY_B) {
		g_title_page = TITLE_PROFILES;
		g_title_at = g_profile;
		g_title_top = 0;
		return;
	}
	if (!(down & KEY_A))
		return;
	g_title_said[0] = 0;
	g_title_top = 0;
	if (g_title_at == 1) {
		g_title_page = TITLE_CREATE;
		g_title_at = 0;
		return;
	}
	if (g_title_at == MENU_HOME && g_xifo_away) {
		visit_go_home();
		return;
	}
	if (g_title_at == 3) {
		if (xifo_chars())
			title_go(TITLE_XCHARS, 0);
		return;
	}
	if (g_title_at == 4) {
		hc_read();
		title_go(TITLE_HARDCORE, 0);
		return;
	}
	if (g_title_at == 5) {
		if (xifo_chars() && visit_read())
			title_go(TITLE_VISIT, 0);
		return;
	}
	if (g_title_at == MENU_GM) {
		if (xifo_chars_ask("Reading the characters...",
				   "\"do\":\"gm\""))
			title_go(TITLE_GM, 0);
		return;
	}
	g_title_deleting = g_title_at == 2;
	g_title_doomed = -1;
	g_title_page = TITLE_CHARS;
	g_title_at = g_profiles[g_profile].character;
	if (g_title_at >= g_login.ncharacters)
		g_title_at = 0;
}

/* character k deleted: the profile's own character still the same one */
static void title_delete(int k)
{
	char err[300], name[16];
	int *own = &g_profiles[g_profile].character;

	snprintf(name, sizeof(name), "%s", g_login.characters[k].name);
	title_draw("Deleting...");
	g_title_good = xi_char_delete(&g_login, k, err, sizeof(err));
	if (!g_title_good) {
		snprintf(g_title_said, sizeof(g_title_said), "%s", err);
		return;
	}
	snprintf(g_title_said, sizeof(g_title_said), "%s was deleted.", name);
	log_line("character %s deleted\n", name);
	if (*own > k || *own >= g_login.ncharacters)
		*own = *own > 0 ? *own - 1 : 0;
	net_profiles_save(g_profiles, g_nprofiles);
	g_title_at = 0;
	g_title_top = 0;
}

/* the characters page: 1 once in the world */
static int title_chars(u32 down)
{
	char err[300];
	int n = g_login.ncharacters;

	if (down & (KEY_DUP | KEY_DDOWN))
		g_title_doomed = -1;
	if (down & KEY_B) {
		g_title_page = TITLE_MENU;
		g_title_at = g_title_deleting ? 2 : 0;
		g_title_top = 0;
	} else if (g_title_deleting && down & KEY_A && n) {
		if (g_title_doomed == g_title_at) {
			g_title_doomed = -1;
			title_delete(g_title_at);
		} else {
			g_title_doomed = g_title_at;
		}
	} else if (down & KEY_Y && n) {
		g_profiles[g_profile].character = g_title_at;
		net_profiles_save(g_profiles, g_nprofiles);
	} else if (down & KEY_A && n) {
		title_draw("Entering the world...");
		if (net_enter(&g_login, &g_zone, &g_huffman, g_title_at, err,
			      sizeof(err))) {
			g_zone.unity_chat_on = (u8)g_unity_chat;
			hotbar_enter();
			g_profiles[g_profile].character = g_title_at;
			return 1;
		}
		g_title_good = 0;
		snprintf(g_title_said, sizeof(g_title_said), "%s", err);
		g_title_page = TITLE_PROFILES;
		g_title_at = g_profile;
	}
	return 0;
}

/* Create this character: on to the characters page with it picked */
static void title_create_go(void)
{
	char err[300];

	if (!g_new.name[0]) {
		g_title_good = 0;
		snprintf(g_title_said, sizeof(g_title_said),
			 "Type a name first.");
		return;
	}
	title_draw("Creating the character...");
	g_title_good = xi_char_create(&g_login, &g_new, err, sizeof(err));
	if (!g_title_good) {
		snprintf(g_title_said, sizeof(g_title_said), "%s", err);
		return;
	}
	log_line("made %s: race %d face %d%c size %d job %d nation %d\n",
		 g_new.name, g_new.race, g_new.face + 1, 'A' + g_new.hair,
		 g_new.size, g_new.job, g_new.nation);
	snprintf(g_title_said, sizeof(g_title_said), "%s was made.",
		 g_new.name);
	g_title_page = TITLE_CHARS;
	g_title_deleting = 0;
	g_title_at = g_title_top = 0;
	for (int k = 0; k < g_login.ncharacters; ++k)
		if (!strcmp(g_login.characters[k].name, g_new.name))
			g_title_at = k;
	g_new.name[0] = 0;
}

static void title_create(u32 down)
{
	if (down & KEY_B) {
		g_title_page = TITLE_MENU;
		g_title_at = 1;
		g_title_top = 0;
	} else if (down & (KEY_DLEFT | KEY_DRIGHT)) {
		new_change(g_title_at, down & KEY_DLEFT ? -1 : 1);
	} else if (down & KEY_A && g_title_at == NEW_NAME) {
		g_title_good = 0;
		g_title_said[0] = 0;
		type_name(g_new.name, sizeof(g_new.name));
	} else if (down & KEY_A && g_title_at == NEW_GO) {
		title_create_go();
	}
}

static int title_pages(void);

/* the sign-in pages: 1 signed in to a character, 0 offline, -1 quit */
static int title_screen(void)
{
	int r;

	g_pol = 1;
	r = title_pages();
	g_pol = 0;
	title_scene_end();
	/* the zone's own music from here */
	audio_music(0);
	return r;
}

static int title_pages(void)
{
	g_nprofiles = net_profiles(g_profiles, NET_PROFILES);
	art_load();
	card_at_start();
	g_local_ok = local_available();
	g_title_page = TITLE_PROFILES;
	g_title_at = g_title_top = 0;
#ifdef OTHER_SERVER
	g_other = other_installed();
	if (jumped_here())
		title_offline();
#endif
	if (g_join_next) {
		g_join_next = 0;
		join_visit();
	}
	update_at_start();
	while (aptMainLoop()) {
		u32 down;

		hidScanInput();
		down = keys_down();
		/* a profile just scanned, signed in to as A would */
		if (g_title_auto) {
			down = KEY_A;
			g_title_auto = 0;
		}
		if (down & KEY_START)
			return -1;
		if (g_title_page == TITLE_PROFILES)
			picks_move(down);
		else
			list_move(down, title_rows(), PAGE_ROWS, &g_title_at,
				  &g_title_top);
		if (down & (KEY_DUP | KEY_DDOWN)) {
			g_forget = -1;
			g_mate_doomed = -1;
			g_hc_doomed = 0;
			g_visit_doomed = g_visit_force = -1;
			g_up_sure = 0;
			g_card_sure = 0;
		}
		if (g_title_page == TITLE_PROFILES) {
			int r = title_profiles(down);

			if (r != -1)
				return r == 0 ? 0 : -1;
		} else if (g_title_page == TITLE_MENU) {
			title_menu(down);
		} else if (g_title_page == TITLE_CHARS) {
			if (title_chars(down))
				return 1;
		} else if (g_title_page == TITLE_CREATE) {
			title_create(down);
		} else if (g_title_page == TITLE_UPDATE) {
			if (title_update(down))
				return -1;
		} else {
			title_xifo(down);
		}
		title_draw("");
	}
	return -1;
}

/*
 * Photo mode (the Main Menu's): a free camera within PHOTO_REACH of us,
 * kept out of walls, and the top screen without the HUD, names or
 * cursor. A saves the top screen as a BMP in PHOTO_DIR (each eye's with
 * 3D on), X sends an emote, Y hides the bottom screen's text, START
 * leaves. Our character stands still, and nothing is sent as the camera
 * moves.
 */
#define PHOTO_REACH 20.0f
#define PHOTO_SPEED 4.0f
#define PHOTO_DIR "sdmc:/3ds/xinet/photos"
enum { PHOTO_OFF, PHOTO_ON, PHOTO_BARE };
static int g_photo, g_photo_list, g_photo_at, g_photo_top;
static int g_photo_shot; /* a picture asked for, taken next frame */
static char g_photo_said[64];

static void photo_show(void)
{
	char keys[64];
	float y = 40;

	if (!g_ui)
		return;
	if (g_photo_list) {
		page_list("Emotes", "", emote_count(), g_photo_at, g_photo_top,
			  emote_row, "", "A: at the target  B: back");
		ui_show(1);
		return;
	}
	backdrop(g_photo == PHOTO_BARE ? "" : "Photo Mode", "");
	if (g_photo == PHOTO_ON) {
		static const char *const lines[] = {
			"Circle pad: move  C-stick: turn",
			"L: down  R: up",
			"A: take a picture",
			"X: emotes  Y: hide this",
			"START: leave",
		};

		for (size_t i = 0; i < ARRAY_SIZE(lines); ++i, y += 18) {
			snprintf(keys, sizeof(keys), "%s",
				 keys_named(lines[i]));
			ui_print(12, y, keys, UI_WHITE);
		}
		ui_print(12, y + 10, g_photo_said, UI_GOLD);
	}
	ui_show(1);
}

static void photo_begin(void)
{
	g_photo = PHOTO_ON;
	g_photo_list = 0;
	g_photo_said[0] = 0;
	log_line("photo mode\n");
	photo_show();
}

static void photo_end(void)
{
	g_photo = PHOTO_OFF;
	g_photo_shot = 0;
	g_tab_dirty = 1;
	log_line("photo mode left\n");
}

/* the free camera, as move() moves it, kept near us and out of walls */
static void photo_move(float dt)
{
	circlePosition cp, cs;
	u32 held = keys_held();
	float f[3], to[3], step = PHOTO_SPEED * dt, look = 1.6f * dt, d2 = 0;

	hidCircleRead(&cp);
	cstick_read(&cs);
	if (abs(cs.dx) > 15)
		g_yaw += look * cs.dx / 150.0f;
	if (abs(cs.dy) > 15)
		g_pitch += look * cs.dy / 150.0f;
	g_pitch = fmaxf(-1.5f, fminf(1.5f, g_pitch));
	forward(f);
	memcpy(to, g_pos, sizeof(to));
	if (abs(cp.dy) > 15)
		for (int i = 0; i < 3; ++i)
			to[i] += f[i] * step * cp.dy / 150.0f;
	if (abs(cp.dx) > 15) {
		to[0] += cosf(g_yaw) * step * cp.dx / 150.0f;
		to[2] -= sinf(g_yaw) * step * cp.dx / 150.0f;
	}
	if (held & KEY_R)
		to[1] += g_up * step;
	if (held & KEY_L)
		to[1] -= g_up * step;
	for (int i = 0; i < 3; ++i)
		d2 += (to[i] - g_me[i]) * (to[i] - g_me[i]);
	if (d2 > PHOTO_REACH * PHOTO_REACH ||
	    (col_ready() && col_ray(g_pos, to, 1) < 1.0f) ||
	    (to[1] - ground(to[0], to[1], to[2])) * g_up < CLEAR)
		return;
	memcpy(g_pos, to, sizeof(to));
}

/*
 * fb, a top screen as the display transfer writes it (240 high columns
 * of BGR, from the bottom up, left to right), as a 400x240 BMP
 */
static int photo_write(const u8 *fb, const char *path)
{
	static const u8 head[54] = {
		'B', 'M', 0x36, 0x65, 0x04, 0, 0, 0,   0, 0, 54, 0, 0, 0,  40,
		0,   0,	  0,	0x90, 0x01, 0, 0, 240, 0, 0, 0,	 1, 0, 24, 0,
	};
	u8 row[400 * 3];
	FILE *f = fopen(path, "wb");
	int ok;

	if (!f)
		return 0;
	ok = fwrite(head, 1, sizeof(head), f) == sizeof(head);
	for (int y = 0; ok && y < 240; ++y) {
		for (int x = 0; x < 400; ++x)
			memcpy(row + x * 3, fb + (x * 240 + y) * 3, 3);
		ok = fwrite(row, 1, sizeof(row), f) == sizeof(row);
	}
	return fclose(f) == 0 && ok;
}

/*
 * The top screen as it shows (a frame of photo mode, so without the
 * HUD), from its framebuffer: each eye's with 3D on. The GPU's own copy
 * of the render target came back empty in Azahar.
 */
static void photo_take(int stereo)
{
	char path[96], stamp[32];
	time_t now = time(NULL);
	int saved = 0;

	g_photo_shot = 0;
	mkdir(PHOTO_DIR, 0777);
	strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", localtime(&now));
	for (int k = 0; k <= stereo; ++k) {
		const u8 *fb = gfxGetFramebuffer(
			GFX_TOP, k ? GFX_RIGHT : GFX_LEFT, NULL, NULL);

		snprintf(path, sizeof(path), "%s/%s%s.bmp", PHOTO_DIR, stamp,
			 k ? "_right" : "");
		saved += fb && photo_write(fb, path);
	}
	snprintf(g_photo_said, sizeof(g_photo_said), "%s %s.bmp",
		 saved ? "Saved" : "Could not save", stamp);
	log_line("photo %s: %d saved\n", stamp, saved);
	photo_show();
}

static void photo_keys(u32 down)
{
	if (g_photo_list) {
		int t = g_target >= 0 ? g_target : g_zone.self_index;
		u32 id = g_target >= 0 ? g_zone.entity[t].id :
					 g_login.character;

		list_move(down, emote_count(), PAGE_ROWS, &g_photo_at,
			  &g_photo_top);
		if (down & KEY_A)
			emote_send(&g_zone, g_photo_at, id, (u16)t,
				   g_zone.stats.job);
		if (down & (KEY_A | KEY_B))
			g_photo_list = 0;
		if (down)
			photo_show();
		return;
	}
	if (down & KEY_A)
		g_photo_shot = 1;
	if (down & KEY_X)
		g_photo_list = 1;
	if (down & KEY_Y)
		g_photo = g_photo == PHOTO_ON ? PHOTO_BARE : PHOTO_ON;
	if (down & (KEY_X | KEY_Y))
		photo_show();
}

/*
 * The data set's tables: names, descriptions, gear, item icons and the
 * zone lines. Read after the first sign-in, and again when a later one
 * plays another set.
 */
static void load_tables(void)
{
	load_lines();
	load_names(&g_item_names, DATA_FILE("items.bin"));
	open_far_names(&g_item_one, DATA_FILE("items_one.bin"));
	open_far_names(&g_item_many, DATA_FILE("items_many.bin"));
	load_names(&g_spell_names, DATA_FILE("spells.bin"));
	load_names(&g_ability_names, DATA_FILE("abilities.bin"));
	load_names(&g_key_item_names, DATA_FILE("keyitems.bin"));
	load_names(&g_title_names, DATA_FILE("titles.bin"));
	load_names(&g_zone_names, DATA_FILE("zones.bin"));
	open_far_names(&g_item_descs, DATA_FILE("descs.bin"));
	load_names(&g_messages, DATA_FILE("messages.bin"));
	load_names(&g_sysmes, DATA_FILE("sysmes.bin"));
	load_names(&g_words, DATA_FILE("words.bin"));
	load_names(&g_statuses, DATA_FILE("statuses.bin"));
	load_names(&g_spell_descs, DATA_FILE("spelldescs.bin"));
	load_names(&g_merit_names, DATA_FILE("merits.bin"));
	load_names(&g_jp_names, DATA_FILE("jobpoints.bin"));
	load_names(&g_ability_descs, DATA_FILE("abilitydescs.bin"));
	g_spell_info =
		read_all(DATA_FILE("spellinfo.bin"), &g_spell_info_size, 0);
	g_ability_info =
		read_all(DATA_FILE("abilityinfo.bin"), &g_ability_info_size, 0);
	load_gear(DATA_FILE("equip.bin"));
	load_item_icons(DATA_FILE("item_icons.bin"));
	g_nlib = hb_lib_load(DATA_FILE("macrolib.txt"), g_lib, HB_LIB_MOST);
	lib_commands();
	log_line("tables read, %lu KB heap free\n", heap_free_kb());
}

static void free_tables(void)
{
	struct names *names[] = {
		&g_item_names,	   &g_spell_names,   &g_ability_names,
		&g_key_item_names, &g_title_names,   &g_zone_names,
		&g_messages,	   &g_sysmes,	     &g_words,
		&g_statuses,	   &g_spell_descs,   &g_merit_names,
		&g_jp_names,	   &g_ability_descs,
	};
	struct far_names *far[] = { &g_item_one, &g_item_many, &g_item_descs };

	for (size_t i = 0; i < ARRAY_SIZE(names); ++i) {
		free(names[i]->bin);
		memset(names[i], 0, sizeof(*names[i]));
	}
	for (size_t i = 0; i < ARRAY_SIZE(far); ++i)
		memset(far[i], 0, sizeof(*far[i]));
	free(g_spell_info);
	free(g_ability_info);
	g_spell_info = g_ability_info = NULL;
	g_spell_info_size = g_ability_info_size = 0;
	free(g_gear_bin);
	g_gear_bin = NULL;
	g_gear_row = 0;
	io_idle_shut(&g_icon_file);
	free(g_icon_index);
	g_icon_index = NULL;
	g_nicons = 0;
	memset(g_icon_item, 0, sizeof(g_icon_item));
	memset(g_icon_used, 0, sizeof(g_icon_used));
	free(g_lines_bin);
	free(g_submaps_bin);
	g_lines_bin = g_submaps_bin = NULL;
	g_zlines = g_submaps = NULL;
	g_nzlines = g_nsubmaps = 0;
}

/*
 * Back to the sign-in menu, as before the first sign-in: the session
 * over and its characters let go. The zone's pack stays until the next
 * zone is read. 0 when the player quits there.
 */
static int back_to_title(void)
{
	char set[32];
	int r;

	session_end();
	g_logout_ms = 0;
	g_leave = 0;
	g_placed = 0;
	audio_music(0);
	log_line("back to the sign-in menu\n");
	/* the GPU done with the last frame, which drew the characters */
	title_draw("");
	gear_clear();
	shadows_clear();
	furn_free();
	ships_free();
	memset(g_player, 0, sizeof(g_player));
	memset(g_ridden, 0, sizeof(g_ridden));
	memset(g_rod, 0, sizeof(g_rod));
	g_pack_zone = -1;
	snprintf(set, sizeof(set), "%s", data_set_name());
	set_attributes();
	r = title_screen();
	if (r < 0)
		return 0;
	if (strcmp(set, data_set_name())) {
		free_tables();
		load_tables();
	}
	set_attributes();
	if (r == 1) {
		counts_again();
		set_tab(TAB_MAIN);
	} else {
		g_counts_kept = 0;
		gear_crowd();
	}
	return 1;
}

int main(void)
{
	bool fast = false;
	int geared, quit = 0;
	C3D_RenderTarget *target;
	u64 last = osGetTime();
	u32 frames = 0, cells = 0, batches = 0, tris = 0;
	float ms = 0.0f;
	/*
	 * ticks spent waiting to begin a frame, drawing it, ending it and
	 * posing the characters before it
	 */
	u64 part[4] = { 0 };
	/* the draw's: the world, names, the tab's page, top, bottom */
	u64 dpart[5] = { 0 }, top[3];
	C3D_Mtx proj, view;

	gfxInitDefault();
	/* the D-pad held in a menu: after a third of a second, 12 a second */
	hidSetRepeatParameters(20, 5);
	g_text = consoleInit(GFX_BOTTOM, NULL);
	/* the console the text goes to while the map shows: drawn nowhere */
	g_hidden = *g_text;
	g_hidden.frameBuffer = malloc(320 * 240 * sizeof(u16));
	APT_CheckNew3DS(&fast);
	if (fast)
		osSetSpeedupEnable(true);
	romfsInit();
	log_line("build %s\n", xi_build_id);
	set_start();
	log_line("audio: %s\n",
		 audio_open() ? "on" : "off (no sdmc:/3ds/dspfirm.cdc?)");
	log_line("sound effects: %s\n", audio_effects_queued() ?
						"on their own thread" :
						"played at once");
	config_load();
	hb_load(&g_hb, HOTBAR_FILE);
	/*
	 * A crowd's every draw carries up to 84 uniform vectors of bones:
	 * about 1.4 KB of commands each, past citro3d's default buffer.
	 */
	C3D_Init(4u << 20);
	aptHook(&g_apt_hook, on_apt, NULL);
	C3D_FrameRate((float)g_fps);
	C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
	target = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8,
					GPU_RB_DEPTH24_STENCIL8);
	C3D_RenderTargetSetOutput(target, GFX_TOP, GFX_LEFT,
				  DISPLAY_TRANSFER_FLAGS);
	/* linked to the screen by eyes(), while 3D is on */
	g_right = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8,
					 GPU_RB_DEPTH24_STENCIL8);
	g_top = target;
	start_reader();
	start_rfx_reader();
	if (!load_shader() || (!load_pack("sdmc:/3ds/xizone/zone.xz3") &&
			       !load_pack("romfs:/zone.xz3"))) {
		printf("START quits\n");
		while (aptMainLoop()) {
			hidScanInput();
			if (keys_down() & KEY_START)
				break;
			gspWaitForVBlank();
		}
		goto out;
	}
	chars_load();
	anim_load();
	geared = gear_open();
	gear_room_hook(rfx_make_room);
	gear_kept_hook(kept_char);
	way_key_items(have_key_item);
	way_spells(may_cast);
	waygrid_start();
	log_line("gear %s, %lu models, %lu KB linear free, %lu KB heap free\n",
		 geared ? "open" : "not open", gear_models(),
		 (unsigned long)(linearSpaceFree() / 1024), heap_free_kb());
	if (geared) {
		/* the title screen in the game's art, or signing in at once */
		g_ui = ui_open(DATA_FILE("ui.pak"), g_u_proj, g_u_view, g_u_uv,
			       g_u_place);
		log_line("ui %s, %lu KB heap free\n",
			 g_ui ? "open" : "not open", heap_free_kb());
		if (g_ui && !tags_open(g_u_view, g_u_uv, g_u_place))
			log_line("names: no room for their texture\n");
		/* the title's pages are drawn with the vertices' layout */
		set_attributes();
		g_net = g_ui ? title_screen() : net_start();
		if (g_net < 0) {
			g_net = 0;
			quit = 1;
		}
		load_tables();
		/* after the reads, the GPU long done with the title's frames */
		ui_image_free(TITLE_LOGO);
		load_dust();
		load_effect_icons(DATA_FILE("status_icons.bin"));
		load_job_icons(DATA_FILE("jobicons.bin"));
		if (!g_net)
			gear_crowd();
		else
			set_tab(TAB_MAIN);
	}
	set_attributes();
	start_camera();

	while (aptMainLoop()) {
		u32 down;
		u64 now = osGetTime();
		float dt = (now - last) / 1000.0f;

		last = now;
		io_idle_tick();
		hidScanInput();
		down = keys_down();
		/*
		 * START logs out first, and a second START, or a server
		 * that does not answer, quits at once
		 */
		if (g_photo && down & KEY_START) {
			photo_end();
			down &= ~(u32)KEY_START;
		}
		if (down & KEY_START && !g_logout_ms &&
		    (!g_net || !g_zone.logged_in) && g_logout_title && g_ui &&
		    !quit) {
			if (!back_to_title())
				break;
			last = osGetTime();
			continue;
		}
		if (down & KEY_START) {
			if (!g_net || !g_zone.logged_in || g_logout_ms)
				break;
			xi_zone_logout(&g_zone);
			g_logout_ms = now;
			log_line("logging out\n");
			say_long("Logging out. Move to cancel, START to quit.");
			on_tab(TAB_MAIN);
			printf("\x1b[18;0Hlogging out: START quits now\x1b[K\n");
			on_tab(TAB_DEBUG);
		}
		if (quit)
			break;
		if (g_leave || (g_logout_ms && now - g_logout_ms > LOGOUT_MS)) {
			if (!(g_logout_title || g_join_next) || !g_ui ||
			    !back_to_title())
				break;
			last = osGetTime();
			continue;
		}
		/*
		 * The connection lost: A signs in again (once the box says
		 * so), as do the tries by themselves; B stays offline, X goes
		 * back to the sign-in menu
		 */
		if (g_lost && g_ui && down & KEY_X) {
			if (!back_to_title())
				break;
			last = osGetTime();
			continue;
		}
		if (g_lost) {
			if (g_signing)
				reconnect();
			else if (down & KEY_A ||
				 (g_retry_at && now >= g_retry_at))
				g_signing = 1;
			else if (down & KEY_B)
				g_lost = 0;
			down &= ~(KEY_A | KEY_B | KEY_X);
		}
		u64 mark[6];

		mark[0] = svcGetSystemTick();
		if (g_photo)
			photo_keys(down);
		else
			keys(down);
		g_dt = dt > 0.1f ? 0.1f : dt;
		play_due_sounds();
		hits_due();
		if (g_photo)
			photo_move(g_dt);
		else if (g_walking)
			walk(g_dt);
		else
			move(g_dt);

		/*
		 * The characters are posed before the frame begins, while the
		 * GPU still draws the last one.
		 */
		u64 t0 = svcGetSystemTick();

		camera(&proj, &view);
		if (g_net)
			net_frame(g_dt);
		rfx_take();
		mark[1] = svcGetSystemTick();
		stream_cells();
		mark[2] = svcGetSystemTick();
		if (g_chars_on)
			anim_pose(&proj, &view, g_dt);
		mark[3] = svcGetSystemTick();
		if (g_chars_on)
			gear_pose(&proj, &view, g_dt);
		if (g_chars_on)
			step_shadows();
		u64 t1 = svcGetSystemTick();

		mark[4] = t0;
		mark[5] = t1;
		slow_frame(mark);
		perf_marks(mark);

		perf_begin();
		u64 t2 = svcGetSystemTick();

		C3D_Mtx left, right;
		int stereo = eyes(&left, &right);

		g_fog_sent = 0;
		render(target, stereo ? &left : &proj, &view, &cells, &batches,
		       &tris);
		u64 d0 = svcGetSystemTick();

		dpart[0] += d0 - t2;
		if (g_net && g_chars_on && !ev_camera_held() &&
		    !g_in_cutscene && !g_photo) {
			names(&view);
			draw_names(stereo ? &left : &proj, 0);
		} else {
			g_ntags = 0;
		}
		u64 d1 = svcGetSystemTick();

		dpart[1] += d1 - d0;

		/* the second eye moves nothing on: its effects step by 0 */
		if (stereo) {
			u32 eye_cells, eye_batches, eye_tris, ctris = g_ctris;
			float dt = g_dt;

			perf_split();
			g_dt = 0.0f;
			render(g_right, &right, &view, &eye_cells, &eye_batches,
			       &eye_tris);
			g_dt = dt;
			if (g_ntags)
				draw_names(&right, 1);
			tris += eye_tris;
			g_ctris += ctris;
			dpart[0] += svcGetSystemTick() - d1;
			d1 = svcGetSystemTick();
		}
		if (g_ui && g_net && tab_page(g_tab)) {
			static u32 cards_were;
			u32 now = cards_seen();

			if (now != cards_were)
				g_tab_dirty = 1;
			cards_were = now;
		}
		if (g_ui && g_net && g_tab_dirty && tab_page(g_tab) &&
		    !g_main && !g_menu && !g_hp_page && !g_ev_page && !g_shop &&
		    !g_bags && !g_mog && !g_trade_prompt && !g_invite_prompt &&
		    !g_res_prompt && !g_pf_prompt && !g_photo && !g_num_open)
			show_tab_page();
		u64 d2 = svcGetSystemTick();

		dpart[2] += d2 - d1;
		synth_tick();
		/* Records' pages, as the server's answers come */
		if (g_ui && g_zone.roe_changes != g_roe_shown &&
		    (g_main == MAIN_ROE_SUBS || g_main == MAIN_ROE_OBJS ||
		     (g_main == MAIN_CHR_HOME && g_chr_kind == CHR_KINDS) ||
		     (g_main == MAIN_CHR_GUIDE && g_roe_id >= 0))) {
			int top = g_chr_top;

			g_roe_shown = g_zone.roe_changes;
			if (g_main == MAIN_CHR_GUIDE) {
				roe_guide(g_roe_id);
				g_chr_top = top;
			}
			show_main();
		}
		/* Status's pages, as what they show comes */
		if (g_ui && g_main == MAIN_STAT_ROWS &&
		    g_zone.status_changes != g_status_shown) {
			g_status_shown = g_zone.status_changes;
			show_main();
		}
		recasts_came();
		macro_tick();
		hotbar_job();
		/* the lists' recasts, each second they count down */
		if (g_ui && g_menu &&
		    (g_menu_list == DO_MAGIC || g_menu_list == DO_ABILITY) &&
		    osGetTime() / 1000 != g_recasts_shown) {
			g_recasts_shown = osGetTime() / 1000;
			show_menu();
		}
		/* the time, each second it shows */
		if (g_ui && g_main == MAIN_INFO_TEXT &&
		    !strcmp(g_info_title, "Current Time") &&
		    osGetTime() / 1000 != g_time_shown) {
			g_time_shown = osGetTime() / 1000;
			time_text();
			show_main();
		}
		/* the pages of what we hold and wear, as the server changes */
		if (g_ui &&
		    (g_main == MAIN_ITEMS || g_main == MAIN_WORN ||
		     g_main == MAIN_PICK || g_main == MAIN_SYNTH) &&
		    g_zone.bag_changes != g_bags_shown) {
			g_bags_shown = g_zone.bag_changes;
			show_main();
		}
		top[0] = top[1] = svcGetSystemTick();
		if (g_ui && g_net && g_placed && !g_photo) {
			hud();
			top[1] = svcGetSystemTick();
			ui_render_top(target);
			if (stereo)
				ui_render_top(g_right);
			g_comb = -1;
		} else if (g_ui && (g_lost || entering())) {
			ui_screen(UI_TOP);
			ui_clear();
			if (entering())
				loading_picture(lobby_zone());
			if (g_lost)
				lost_window();
			ui_screen(UI_BOTTOM);
			ui_render_top(target);
			if (stereo)
				ui_render_top(g_right);
			g_comb = -1;
		}
		if (g_tab == TAB_MAP && page_is_open())
			leave_map_for_page();
		top[2] = svcGetSystemTick();
		if (g_map && g_frame % MAP_EVERY == 0)
			render_map();
		u64 d3 = svcGetSystemTick();

		dpart[3] += d3 - d2;
		slow_top(d2, top, d3);
		if (ui_shown()) {
			ui_render();
			g_comb = -1;
		}
		fit_budget(tris + g_ctris, perf_need_ms(), perf_gpu_need_ms());
		uncap_cells();
		perf_count(batches);
		u64 t3 = svcGetSystemTick();

		dpart[4] += t3 - d3;

		/* after the frame's drawing, which waits for it */
		if (g_photo_shot)
			photo_take(g_3d_on);
		perf_end();
		part[3] += t1 - t0;
		part[0] += t2 - t1;
		part[1] += t3 - t2;
		part[2] += svcGetSystemTick() - t3;
		ms += dt * 1000.0f;
		if (++frames == 30) {
			on_tab(TAB_DEBUG);
			printf("\x1b[2;0H%5.1f fps  %5.1f ms a frame\x1b[K\n"
			       "CPU %5.1f ms  GPU %5.1f ms\x1b[K\n"
			       "%lu cells, %lu draws, %lu triangles\x1b[K\n"
			       "draw distance %.0f, far models %.0f (%.0f%%)\x1b[K\n"
			       "speed %.0f, at %.1f %.1f %.1f\x1b[K\n"
			       "pose %.1f begin %.1f draw %.1f end %.1f\x1b[K\n"
			       "chars %s, far %s: %lu draws, %lu tris\x1b[K\n"
			       "\ntouch left: far on/off, right: distance\x1b[K\n",
			       1000.0f * frames / ms, ms / frames,
			       C3D_GetProcessingTime(), C3D_GetDrawingTime(),
			       cells, batches, tris, g_far, g_lod,
			       g_scale * 100.0f, g_speed, g_pos[0], g_pos[1],
			       g_pos[2],
			       part[3] * 1000.0f / SYSCLOCK_ARM11 / frames,
			       part[0] * 1000.0f / SYSCLOCK_ARM11 / frames,
			       part[1] * 1000.0f / SYSCLOCK_ARM11 / frames,
			       part[2] * 1000.0f / SYSCLOCK_ARM11 / frames,
			       g_chars_on ? "on" : "off",
			       anim_far_on ? "on" : "off", g_cdraws, g_ctris);
			log_line(
				"z%u %.1f fps, %lu cells %lu tris, scale %.2f, GPU %.1f, pose %.1f begin %.1f draw %.1f end %.1f ms, read %lu KB, %lu KB in, %lu KB linear, %lu KB heap free\n",
				g_pack_zone < 0 ? 0 : g_pack_zone,
				1000.0f * frames / ms, cells, tris, g_scale,
				C3D_GetDrawingTime(),
				part[3] * 1000.0f / SYSCLOCK_ARM11 / frames,
				part[0] * 1000.0f / SYSCLOCK_ARM11 / frames,
				part[1] * 1000.0f / SYSCLOCK_ARM11 / frames,
				part[2] * 1000.0f / SYSCLOCK_ARM11 / frames,
				(unsigned long)(g_asked_bytes >> 10),
				(unsigned long)(g_geo_bytes >> 10),
				(unsigned long)(linearSpaceFree() >> 10),
				heap_free_kb());
			log_line("  at %.0f %.0f %.0f, ", g_pos[0], g_pos[1],
				 g_pos[2]);
			log_line("yaw %.1f pitch %.1f, %.4s at %.1f, 3D %s, ",
				 g_yaw, g_pitch, weather_folder(), vana_hour(),
				 stereo ? "on" : "off");
			log_line("GPU needs %.1f ms\n", perf_gpu_need_ms());
			log_line("  draw: world %.1f (%lu draws), ",
				 dpart[0] * 1000.0f / SYSCLOCK_ARM11 / frames,
				 (unsigned long)g_cdraws);
			log_line("names %.1f, page %.1f, ",
				 dpart[1] * 1000.0f / SYSCLOCK_ARM11 / frames,
				 dpart[2] * 1000.0f / SYSCLOCK_ARM11 / frames);
			log_line("top %.1f, bottom %.1f ms\n",
				 dpart[3] * 1000.0f / SYSCLOCK_ARM11 / frames,
				 dpart[4] * 1000.0f / SYSCLOCK_ARM11 / frames);
			{
				u32 made, kinds;

				gear_counts(&made, &kinds);
				log_line("  posed %lu of %lu characters, ",
					 (unsigned long)gear_posed(),
					 (unsigned long)made);
				log_line("%lu kinds, nearest not shown %.1f\n",
					 (unsigned long)kinds,
					 nearest_unshown());
			}
			{
				struct gear_heap h;

				gear_heap(&h);
				log_line(
					"  heap: frames %lu, %lu model races %lu, ",
					(unsigned long)(h.frames >> 10),
					(unsigned long)h.nmodels,
					(unsigned long)(h.models >> 10));
				log_line(
					"players' %lu KB, %lu at most in a block\n",
					(unsigned long)(h.players >> 10),
					(unsigned long)(heap_largest() >> 10));
			}
			perf_log(frames);
			log_music();
			memset(dpart, 0, sizeof(dpart));
			g_asked_bytes = 0;
			if (g_net) {
				printf(NET_STATUS, g_zone.zone,
				       g_players - g_dressed, g_dressed,
				       g_models_drawn, g_modelled, g_me_speed,
				       g_me_speed_base);
				show_health();
			}
			frames = 0;
			ms = 0.0f;
			memset(part, 0, sizeof(part));
		}
	}
	if (g_net) {
		log_counts(&g_zone);
		xi_zone_stop(&g_zone);
	}
out:
	free_pack();
	stop_reader();
	stop_rfx_reader();
	gear_stop();
	/* its threads, and the DSP, stopped before the C library ends */
	audio_close();
	log_close();
	C3D_Fini();
	romfsExit();
	gfxExit();
	/* left up, the console shows an error and restarts on close */
	if (g_soc_up) {
		socExit();
		psExit();
	}
	local_quit();
	return 0;
}
