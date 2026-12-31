/* SPDX-License-Identifier: MIT */
/* The 3D map (map3d.h). mesh.bin's layout is in tools/mesh_nds.py. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/collide.h"
#include "../../3ds/net/xinet.h"
#include "../../3ds/sky.h"
#include "lz11.h"
#include "map3d.h"
#include "npc.h"
#include "page.h"
#include "pak.h"
#include "settings.h"

#define HEAD 32
#define TABLE 16
#define ENTRY 24
/* an entry with a far copy of its list (tools/far_nds.py) */
#define ENTRY_FAR 32
#define MAX_TILE 32
/* polygon ids: a sprite's, and the see-through copy's, which must differ */
#define SPRITE_ID 3
#define GHOST_ID 4
#define SKY_ID 6
/* the lists a cell sees at most */
#define SIGHT_MOST 256
#define CELL_BYTES 20
#define SIGHT_BYTES 20
/* how near a cell's edge the next is read ahead, a share of its side */
#define AHEAD_SHARE 4
/*
 * lists loaded at once, and a list's groups at most. A town's view takes
 * more than a megabyte of lists: only the DSi has the memory for it.
 */
#define CACHE 96
#define CACHE_BYTES_DSI (4096 * 1024)
#ifndef CACHE_BYTES_DS
#define CACHE_BYTES_DS (512 * 1024)
#endif
/*
 * The heap the cache leaves the rest of the client, in one piece: gear,
 * sounds and Wi-Fi fail without it, and a DS online has little.
 */
#define SPARE_BYTES (96 * 1024)
#define GROUPS 128
#define READ_TRIES 3
/*
 * the camera (1/16 yalm): what it sees, from NEAR to FAR, the place it
 * looks at over the player's feet, and how far it stands from it
 */
/* settings.txt "near" (1/16 yalm) and "wbuf=on" try other depth setups */
static int near_plane = 4;
static bool w_buffer;
#define NEAR near_plane
#define FAR (30 * 16)
/* past this, along the camera's forward, a group's far copy is drawn */
#define FAR_FROM (12 * 16)
/* and from here on, as many as it takes to fit the view in BUDGET */
#define FAR_LEAST (4 * 16)
/*
 * a list's triangles have their middles in its tile and in a band of
 * heights this tall (mesh_nds.py), and most reach no more than LIST_OVER
 * past them
 */
#define BAND (32 * 16)
#define LIST_OVER (8 * 16)
#define EYE 16
#define AWAY_MIN (3 * 16)
#define AWAY_MAX (15 * 16)
#define AWAY_FIRST (6 * 16)
/*
 * when something is between it and the player, it stands PULL_GAP short
 * of it, no nearer than PULL_LEAST, and goes back out by PULL_STEP a
 * frame once the way is clear (1/16 yalm)
 */
#define PULL_GAP 5
#define PULL_LEAST 16
/* nearer than this, the player is not drawn */
#define CLOSE_UP 24
#define PULL_STEP 3
/* how far the player moves before the camera's ray is cast again */
#define RAY_AGAIN 4
/* its tilt down, degrees, and its view from top to bottom */
#define PITCH_MIN 10.0f
#define PITCH_MAX 60.0f
#define PITCH_FIRST 30.0f
#define VIEW_DEGREES 60
/*
 * the screen's half width and height over the distance, 4.12: the
 * view's half angle's tangent, and the width's by the screen's shape
 */
#define TAN_Y 2365
#define TAN_X (TAN_Y * SCREEN_WIDTH / SCREEN_HEIGHT)
/* the sides' secants, 4.12: a ball's reach across each side */
#define SEC_Y 4730
#define SEC_X 5169
/* pixels from the screen's middle to its top for a tangent of 1 */
#define FOCAL (SCREEN_HEIGHT / 2 * 4096 / TAN_Y)
/*
 * the groups' cost a frame aims at: the 3D engine keeps 2048 polygons and
 * 6144 vertices, but those off the screen are not kept, and a group's box
 * takes in some. While the engine still has room, up to BUDGET_MOST goes.
 */
#define BUDGET 3500
#define BUDGET_MOST 5500
/*
 * A group's cost counts its polygons off the screen too, so the engine
 * can fill before BUDGET. Then the far copies go by a budget that falls
 * by half the cost left out and climbs back by FIT_CLIMB a frame while
 * the engine has FIT_ROOM polygons spare, never under FIT_LEAST.
 */
#define FIT_LEAST 1024
#define FIT_CLIMB 16
#define FIT_ROOM 256
/* the groups a frame draws at most */
#define FRAME_GROUPS 1024
/*
 * the fog starts this far from the camera and is whole by view_end. The
 * 3D engine fogs by depths of 15 bits, z over w from -1 to 1
 * made 0 to 0x7FFF, from its fog's offset over 32 steps of 0x400 >> its
 * shift each: near the far plane, depths grow slowly, so those few
 * yalms are only a few dozen of them.
 */
#define FOG_FROM (view_end * 4 / 5)
/* the colour the camera sees where nothing is, before a zone's sky */
#define NO_SKY 0x607080
/* the see-through copy stands this far from the camera (1/16 yalm) */
#define GHOST_AWAY 6
/* where a far piece ends when shrunk (shrink()), 1/16 yalm */
#define SHRUNK_TO (view_end - 16)
/* how far the sky stands (1/16 yalm): behind all the map */
#define SKY_AWAY (FAR - 4)
/* the sky's rows: three from its colours, then the fog's */
#define SKY_ROWS 4
/* GXSTAT: the geometry engine is running commands */
#define GE_BUSY (1u << 27)
/* what the 3D engine holds of a frame, and the pieces queued for one */
#define POLYGONS 2048
#define VERTICES 6144
#define PIECES 64
/* polygons short of full, the map stops */
#define ROOM_LEFT 32
/*
 * The 3D engine draws up to 48 lines ahead of the screen, and each polygon
 * costs time on every line it crosses. Where too many cross, as when the
 * camera looks level down a street, the buffer runs out and those lines
 * come out blank on a real DS. melonDS doesn't show it. So with fewer than
 * LINES_LOW left the view ends nearer, the fog with it, and past
 * LINES_EASY it goes back out (1/16 yalm a frame).
 */
#define LINES_LOW 6
#define LINES_EASY 16
#define LINES_LEAST 2
#define REACH_LEAST (12 * 16)
#define REACH_IN 8
#define REACH_OUT 1
/* the fit's fall when the line buffer is low */
#define FIT_FALL 256
/* how long a wait for the geometry engine goes before it is a fault */
#define GE_WAIT_MOST 4000000
/*
 * texture memory, banks A to D in LCD mode: the map's textures fill A to
 * C, and D is the characters' (npc.c)
 */
#define TEXTURE_LCD ((uint16_t *)0x06800000)
#define SLOT_BYTES (128 * 1024)
/*
 * palette memory (bank F): the map's colour pairs, past the characters'
 * and the effects' palettes (npc.h)
 */
#define MAP_PALETTE 0x2000
#define PAIR_BYTES 0x2000
_Static_assert(NPC_FX_PALETTE + 64 <= MAP_PALETTE,
	       "the effects' palette runs into the map's");
#define COPY_STEP 4096

struct entry {
	int16_t col, row;
	/* its place in cache, or -1 */
	int16_t slot;
	/* its middle's height, 1/16 yalm */
	int32_t height;
	uint32_t at, n, whole;
};

/*
 * a list's group: its cost (mesh_nds.py), its box's middle from the tile's
 * and half its size (1/16 yalm), and its list
 */
struct group {
	uint16_t cost;
	int16_t mid[3], half[3];
	const uint32_t *list;
};

static char path[96];
/* mesh.bin, open while its zone is: a list is read with one seek */
static FILE *file;
static int tile = 16;
/* a place to stand, from mesh.bin */
static int32_t start[3];
/*
 * the lists, then each one's far copy in the same order, its whole 0 where
 * the zone has none
 */
static struct entry *entries;
static int nentries;
/*
 * each list's box from its tile's middle, in yalms: all zero till a copy
 * has loaded. It outlives the copy, else a list whose guessed box is in
 * view and whose own is not would load again and again. NULL without room.
 */
static struct bounds {
	int8_t least[3], most[3];
} *bounds;
static uint32_t lists_at;
static bool on;
/*
 * the walkable cells, by row, column and level, and what each sees: its
 * lists with a bit for each of their groups (tools/pvs_nds.py)
 */
struct cell {
	int16_t col, row, level;
	uint32_t at, n, whole;
};
static struct cell *cells;
static int ncells;
/* a cell's side (1/16 yalm) */
static int cell_side = 8 * 16;
static uint32_t sights_at;
/* the cell the player is in, and what it sees, or -1 for none */
static int here = -1;
struct sight {
	uint16_t list;
	/* a bit for each group, 0 to 63 then 64 to 127 */
	uint64_t groups[2];
};
static struct sight sight[SIGHT_MOST];
static int nsight;
/*
 * the cell the player is walking toward, read ahead near an edge, and
 * what it sees, or -1; and how often a cell had to be read on crossing
 */
static int ahead_cell = -1;
static struct sight ahead[SIGHT_MOST];
static int nahead;
static uint32_t late;
/*
 * the camera: its turn and tilt (degrees), how far it stands (1/16
 * yalm), all kept across zones; its axes, right, up and forward, as
 * floats and 4.12, and the place it stands and looks at (1/16 yalm)
 */
static float yaw = 45.0f, pitch = PITCH_FIRST;
static int away = AWAY_FIRST;
/* seen from the player's eyes: no distance, and what it was is kept */
static bool first_person;
static int away_kept;
static float pitch_kept;
/* how far it stands now, pulled in by what is in the way (1/16 yalm) */
static int pulled = AWAY_FIRST;
static float axis[9];
static int16_t axes12[9];
static int32_t eye[3], target[3];
/*
 * the same in 1/256 yalm, as the game's places: the map and characters
 * are put by these, so the view moves smoothly and not in 1/16 steps
 */
static int32_t fine_eye[3], fine_target[3];
/* the player's place (1/16 yalm) */
static int32_t player_at[3];
/* a cutscene has the camera (map3d_cut()) */
static bool cut_on;
/*
 * the view: the tangents of half its height and width and their secants,
 * 4.12, the pixels to a tangent of 1, and its height as libnds's angle
 */
static int32_t tan_y = TAN_Y, tan_x = TAN_X, sec_y = SEC_Y, sec_x = SEC_X;
static int32_t view_focal = FOCAL;
static int view_angle = VIEW_DEGREES * DEGREES_IN_CIRCLE / 360;
/* the frame is left out, as the geometry engine is behind; how often */
static bool behind;
static uint32_t skipped;
/* the cost of the doors and lifts drawn this frame */
static int leaves_cost;
/* the textures' bytes taken in the third slot, past the map's */
static uint32_t slot2_used;
/* a room: black behind it, and no weather */
static bool indoors;
/* the frame's pieces (map3d_piece()), and how many of the last were drawn */
static struct {
	const struct map3d_list *lists;
	int n, cost, angle, tilt, reach;
	bool kept;
	int32_t pos[3];
} pieces[PIECES];
static int npieces, pieces_drawn;
/* the kept pieces' cost (map3d_piece_kept()), this frame's and the last's */
static int kept_cost, kept_last;
/* the most polygons and vertices a frame had since map3d_behind() */
static int most_polys, most_verts;
/*
 * the groups a frame left out since map3d_behind(): over the cost left,
 * or after the engine ran full, the most in one frame, the frames with
 * any, and the pieces left out
 */
static int most_over_cost, most_cut, cut_frames, pieces_left;
/* the engine's counts once the map's groups are sent, and the frames over */
static int most_map_polys, most_map_verts, over_frames, biggest_group;
/* how far the view goes now, its least since map3d_behind(), and the fog's */
static int view_end = FAR, view_end_lowest = FAR, fog_reach;
static int under_frames, overflow_frames, fewest_lines = 99, ge_stuck;
static int frame_over_cost, frame_cut, frame_cut_cost;
/* the far copies' budget now, and its lowest since map3d_behind() */
static int fit_budget = BUDGET, fit_lowest = BUDGET;

static struct {
	int e;
	uint32_t *list;
	uint32_t drawn;
	int ngroups;
	struct group *groups;
} cache[CACHE];
static uint32_t frame, cache_bytes;
/*
 * the entry the last view wanted and did not have, or -1, and what for:
 * the cell ahead, which takes only free room, the better copy of a list it
 * has, which takes no other's place in view, or a hole in the view
 */
static int wanted = -1;
static enum { FOR_AHEAD, FOR_BETTER, FOR_HOLE } wanted_for;

static int16_t s16_at(const uint8_t *p)
{
	return (int16_t)(p[0] | p[1] << 8);
}

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t u64_at(const uint8_t *p)
{
	return u32_at(p) | (uint64_t)u32_at(p + 4) << 32;
}

/* x over d, rounded down, for negative x too */
static int floor_div(int x, int d)
{
	return x >= 0 ? x / d : -((-x + d - 1) / d);
}

/* n bytes of mesh.bin from byte at into out. 0 when they were read. */
static int read_at(uint32_t at, uint32_t n, void *out)
{
	return file && !fseek(file, (long)at, SEEK_SET) &&
		       fread(out, 1, n, file) == n ?
		       0 :
		       -1;
}

static void free_cache(void)
{
	int i;

	for (i = 0; i < CACHE; i++) {
		free(cache[i].list);
		free(cache[i].groups);
		cache[i].groups = NULL;
		cache[i].list = NULL;
		cache[i].e = -1;
	}
	cache_bytes = 0;
}

static void drop(int c)
{
	if (cache[c].list)
		cache_bytes -= entries[cache[c].e].whole;
	if (cache[c].e >= 0)
		entries[cache[c].e].slot = -1;
	free(cache[c].list);
	free(cache[c].groups);
	cache[c].groups = NULL;
	cache[c].list = NULL;
	cache[c].e = -1;
}

void map3d_close(void)
{
	if (!on)
		return;
	on = false;
	map3d_cut(NULL, NULL, 0);
	if (file)
		fclose(file);
	file = NULL;
	free_cache();
	free(entries);
	entries = NULL;
	free(bounds);
	bounds = NULL;
	nentries = 0;
	free(cells);
	cells = NULL;
	ncells = 0;
	REG_DISPCNT &= ~(ENABLE_3D | DISPLAY_BG0_ACTIVE);
	vramSetBankF(VRAM_F_SPRITE_EXT_PALETTE);
	vramSetPrimaryBanks(VRAM_A_MAIN_BG_0x06000000,
			    VRAM_B_MAIN_BG_0x06020000,
			    VRAM_C_MAIN_BG_0x06040000,
			    VRAM_D_MAIN_BG_0x06060000);
}

/* Copies n bytes of mesh.bin, from at, into VRAM at dest, a step at a time. */
static int copy_in(uint32_t at, uint32_t n, uint16_t *dest, uint8_t *step)
{
	uint32_t done;

	for (done = 0; done < n; done += COPY_STEP) {
		uint32_t k = n - done < COPY_STEP ? n - done : COPY_STEP;

		if (read_at(at + done, k, step))
			return -1;
		DC_FlushRange(step, k);
		dmaCopyHalfWords(3, step, dest + done / 2, k);
	}
	return 0;
}

/*
 * Copies the textures into texture memory, each of its three slots from
 * its start, and their colour pairs into palette memory.
 */
static int load_textures(uint32_t bytes)
{
	uint8_t head[16], *step = malloc(COPY_STEP);
	uint32_t n[4], at = HEAD + 16;
	int i, bad = !step || read_at(HEAD, 16, head);

	for (i = 0; i < 4 && !bad; i++)
		n[i] = u32_at(head + 4 * i);
	if (bad || n[0] > SLOT_BYTES || n[1] > SLOT_BYTES ||
	    n[2] > SLOT_BYTES || n[3] > PAIR_BYTES ||
	    16 + n[0] + n[1] + n[2] + n[3] != bytes) {
		free(step);
		return -1;
	}
	slot2_used = n[2];
	vramSetPrimaryBanks(VRAM_A_LCD, VRAM_B_LCD, VRAM_C_LCD, VRAM_D_LCD);
	for (i = 0; i < 3 && !bad; i++) {
		bad = copy_in(at, n[i], TEXTURE_LCD + i * SLOT_BYTES / 2, step);
		at += n[i];
	}
	vramSetPrimaryBanks(VRAM_A_TEXTURE_SLOT0, VRAM_B_TEXTURE_SLOT1,
			    VRAM_C_TEXTURE_SLOT2, VRAM_D_TEXTURE_SLOT3);
	vramSetBankF(VRAM_F_LCD);
	if (!bad)
		bad = copy_in(at, n[3], VRAM_F + MAP_PALETTE / 2, step);
	vramSetBankF(VRAM_F_TEX_PALETTE);
	free(step);
	return bad;
}

/*
 * The sky's rows from the top of the screen down: each one's screen row
 * and, but for the last, how far up its colour is taken from (0 the
 * horizon, 1 overhead). They do not move with the camera's tilt: tilted
 * down as it is played, a true sky would show the horizon's colour only.
 */
static const int sky_y[SKY_ROWS] = { 0, 24, 48, 80 };
static const float sky_up[SKY_ROWS - 1] = { 0.36f, 0.1f, 0.0f };
static unsigned int sky_rgb[SKY_ROWS];
static bool sky_on;
static unsigned int fog_rgb = NO_SKY;
/*
 * How far the hour fades the 3D layer to black, in 16ths (main.c sets
 * the blend). The sky and the fog are drawn brighter by as much, so
 * only the map and what stands on it darken. The game's world tint
 * gives it: NIGHT_FULL or more is full day, and night stops at
 * NIGHT_MOST so the map stays readable.
 */
#define NIGHT_FULL 0xC0
#define NIGHT_MOST 9
static int night;

/* Sets the fog's colour and the colour behind everything (0xRRGGBB). */
static void set_fog(unsigned int rgb)
{
	int r = rgb >> 19 & 31, g = rgb >> 11 & 31, b = rgb >> 3 & 31;

	fog_rgb = rgb;
	glFogColor(r, g, b, 31);
	glClearColor(r, g, b, 31);
}

/* The 3D engine's fog depth (15 bits) at d (1/16 yalm) from the camera. */
static int fog_depth(int d)
{
	float n = NEAR / 16.0f, f = FAR / 16.0f;
	float z = (f + n) / (f - n) - 2 * f * n / ((f - n) * (d / 16.0f));

	return (int)((z + 1) / 2 * 0x7FFF);
}

/* The fog's shift: its 32 steps the fewest depths to the view's end. */
static int fog_shift(void)
{
	int span = fog_depth(view_end) - fog_depth(FOG_FROM), shift = 10;

	while (shift > 0 && (0x400 >> shift) * 32 < span)
		shift--;
	return shift;
}

/* Puts the fog where the view ends now. */
static void place_fog(void)
{
	int i, shift = fog_shift(), from = fog_depth(FOG_FROM);
	/* whole at the step the view's end is in */
	int steps = (fog_depth(view_end) - from) / (0x400 >> shift) + 1;

	fog_reach = view_end;
	glFogShift(shift);
	glFogOffset(from);
	for (i = 0; i < 32; i++)
		glFogDensity(i, i >= steps ? 127 : i * 127 / steps);
}

static void start_3d(void)
{
	static bool done;

	if (!done) {
		done = true;
		near_plane = atoi(settings_get("near", "4"));
		if (near_plane < 1 || near_plane > 64)
			near_plane = 4;
		w_buffer = !strcmp(settings_get("wbuf", "off"), "on");
		log_line("3d: near %d, %s buffer\n", near_plane,
			 w_buffer ? "W" : "Z");
		glInit();
		glEnable(GL_TEXTURE_2D | GL_BLEND | GL_FOG);
		place_fog();
		set_fog(NO_SKY);
		glClearPolyID(63);
		glClearDepth(GL_MAX_DEPTH);
		glViewport(0, 0, 255, 191);
	}
	REG_BG0CNT = BG_PRIORITY(3);
	REG_DISPCNT |= ENABLE_3D | DISPLAY_BG0_ACTIVE;
	vramSetBankF(VRAM_F_TEX_PALETTE);
}

/* Reads the walkable cells' table: n cells, from byte at. */
static int read_cells(int n, uint32_t at)
{
	uint8_t *table = malloc((size_t)n * CELL_BYTES + 1);
	int i;

	cells = malloc(sizeof(*cells) * n + 1);
	if (!table || !cells || read_at(at, (uint32_t)n * CELL_BYTES, table)) {
		log_line("%s: no room for its %d cells\n", path, n);
		free(table);
		return -1;
	}
	for (i = 0; i < n; i++) {
		const uint8_t *p = table + i * CELL_BYTES;

		cells[i].col = s16_at(p);
		cells[i].row = s16_at(p + 2);
		cells[i].level = s16_at(p + 4);
		cells[i].at = u32_at(p + 8);
		cells[i].n = u32_at(p + 12);
		cells[i].whole = u32_at(p + 16);
	}
	ncells = n;
	sights_at = at + (uint32_t)n * CELL_BYTES;
	here = -1;
	ahead_cell = -1;
	nsight = 0;
	free(table);
	return 0;
}

/* Reads the lists' table, its entries size bytes each. */
static int read_tables(uint32_t at, int size)
{
	uint8_t head[TABLE], *table;
	int i;

	if (read_at(at, TABLE, head))
		return -1;
	nentries = (int)u32_at(head);
	lists_at = u32_at(head + 4) + (uint32_t)nentries * size;
	if (read_cells((int)u32_at(head + 8), u32_at(head + 12)))
		return -1;
	table = malloc((size_t)nentries * size);
	entries = calloc((size_t)nentries * 2 + 1, sizeof(*entries));
	if (!table || !entries ||
	    read_at(u32_at(head + 4), (uint32_t)nentries * size, table)) {
		log_line("%s: no room for its %d lists\n", path, nentries);
		free(table);
		return -1;
	}
	for (i = 0; i < nentries; i++) {
		const uint8_t *p = table + i * size;
		struct entry *e = &entries[i], *far = e + nentries;

		e->col = s16_at(p);
		e->row = s16_at(p + 2);
		e->slot = -1;
		e->height = (int32_t)u32_at(p + 4);
		*far = *e;
		e->at = u32_at(p + 8);
		e->n = u32_at(p + 12);
		e->whole = u32_at(p + 16);
		if (size == ENTRY_FAR) {
			far->at = u32_at(p + 20);
			far->n = u32_at(p + 24);
			far->whole = u32_at(p + 28);
		}
	}
	free(table);
	bounds = calloc((size_t)nentries + 1, sizeof(*bounds));
	return 0;
}

/* Sets the camera's axes from its turn and tilt. */
static void axes_from(float turn, float tilt)
{
	float t = turn * (float)M_PI / 180.0f, p = tilt * (float)M_PI / 180.0f;
	float sp = sinf(p), cp = cosf(p), st = sinf(t), ct = cosf(t);
	int i;

	/*
	 * right, up and forward in the game's space, whose y grows down, as
	 * tools/sprite_nds.camera_basis(): turned clockwise from north, and
	 * looking down by the tilt
	 */
	axis[0] = ct;
	axis[1] = 0;
	axis[2] = -st;
	axis[3] = sp * st;
	axis[4] = -cp;
	axis[5] = sp * ct;
	axis[6] = st * cp;
	axis[7] = sp;
	axis[8] = ct * cp;
	for (i = 0; i < 9; i++)
		axes12[i] = (int16_t)lroundf(axis[i] * 4096);
}

static void set_axes(void)
{
	if (!cut_on)
		axes_from(yaw, pitch);
}

/*
 * Puts the camera away from the place it looks at, along its forward:
 * as far as it is set to stand, or nearer when the collision mesh is in
 * the way, as the game's camera does under a roof.
 */
static void place_eye(void)
{
	/* the last ray's place, turn, tilt and distance, and how clear */
	static int32_t was[3];
	static float was_yaw = -1, was_pitch, clear = 1.0f;
	static int was_away;
	float from[3], to[3];
	int i, most;

	if (cut_on)
		return;
	/* the ray is slow: once the camera has moved enough to change it */
	if (yaw != was_yaw || pitch != was_pitch || away != was_away ||
	    abs(target[0] - was[0]) + abs(target[1] - was[1]) +
			    abs(target[2] - was[2]) >=
		    RAY_AGAIN) {
		for (i = 0; i < 3; i++) {
			from[i] = target[i] / 16.0f;
			to[i] = (target[i] - axis[6 + i] * away) / 16.0f;
			was[i] = target[i];
		}
		was_yaw = yaw;
		was_pitch = pitch;
		was_away = away;
		clear = col_ready() && away ? col_ray(from, to, 1) : 1.0f;
	}
	most = (int)(away * clear) - (clear < 1.0f ? PULL_GAP : 0);
	if (most < PULL_LEAST && !first_person)
		most = PULL_LEAST;
	if (most < 0)
		most = 0;
	if (most < pulled)
		pulled = most;
	else
		pulled = pulled + PULL_STEP < most ? pulled + PULL_STEP : most;
	for (i = 0; i < 3; i++)
		eye[i] = target[i] - (int32_t)(axis[6 + i] * pulled);
	for (i = 0; i < 3; i++)
		fine_eye[i] =
			fine_target[i] - (int32_t)(axis[6 + i] * pulled * 16);
}

int map3d_open(const char *dir)
{
	uint8_t head[HEAD];
	uint32_t tex_bytes;
	uint64_t t = xi_ms();
	int i, version;

	map3d_close();
	snprintf(path, sizeof(path), "%s/mesh.bin", dir);
	file = fopen(path, "rb");
	version = read_at(0, HEAD, head) || memcmp(head, "XN3D", 4) ?
			  0 :
			  s16_at(head + 4);
	if (version != 12 && version != 13) {
		if (file)
			fclose(file);
		file = NULL;
		return -1;
	}
	tex_bytes = u32_at(head + 12);
	for (i = 0; i < 3; i++)
		start[i] = (int32_t)u32_at(head + 16 + 4 * i);
	tile = s16_at(head + 30);
	/* older files have 0 here, from when cells were all 8 yalms */
	cell_side = (s16_at(head + 6) ? s16_at(head + 6) : 8) * 16;
	wanted = -1;
	for (i = 0; i < CACHE; i++)
		cache[i].e = -1;
	if (tile < 1 || tile > MAX_TILE ||
	    read_tables(HEAD + tex_bytes, version == 13 ? ENTRY_FAR : ENTRY) ||
	    load_textures(tex_bytes)) {
		log_line("%s: did not open\n", path);
		fclose(file);
		file = NULL;
		free(entries);
		entries = NULL;
		free(bounds);
		bounds = NULL;
		return -1;
	}
	on = true;
	set_axes();
	start_3d();
	log_line("%s: %d lists, %lu KB of textures, %lu ms\n", path, nentries,
		 (unsigned long)(tex_bytes >> 10),
		 (unsigned long)(xi_ms() - t));
	return 0;
}

/*
 * A weather's folder in a zone's files, by its number (0x00A, 0x057),
 * as the 3DS client names them
 */
static const char *const weathers[] = {
	"fine", "suny", "clod", "mist", "dryw", "heat", "rain",
	"squl", "dust", "sand", "wind", "stom", "snow", "bliz",
	"thdr", "bolt", "aura", "ligt", "fogd", "dark",
};

/* The sky's colour up from the horizon, between the two round it. */
static unsigned int sky_colour(const unsigned int c[SKY_COLOURS],
			       const float h[SKY_COLOURS], float up)
{
	unsigned int rgb = 0;
	float k;
	int i = 0, shift;

	while (i < SKY_COLOURS - 2 && up > h[i + 1])
		i++;
	k = h[i + 1] > h[i] ? (up - h[i]) / (h[i + 1] - h[i]) : 1.0f;
	k = k < 0.0f ? 0.0f : k > 1.0f ? 1.0f : k;
	for (shift = 16; shift >= 0; shift -= 8) {
		int a = c[i] >> shift & 255, b = c[i + 1] >> shift & 255;

		rgb |= (unsigned int)(a + (int)((b - a) * k)) << shift;
	}
	return rgb;
}

/* at is the byte in the third slot, which bank C holds */
static void copy_texture(uint32_t at, const void *texels, uint32_t bytes)
{
	DC_FlushRange(texels, bytes);
	/* the frame being drawn does not read texture memory in VBlank */
	swiWaitForVBlank();
	vramSetBankC(VRAM_C_LCD);
	dmaCopyHalfWords(3, texels, TEXTURE_LCD + SLOT_BYTES + at / 2, bytes);
	vramSetBankC(VRAM_C_TEXTURE_SLOT2);
}

uint32_t map3d_texture(const void *texels, uint32_t bytes)
{
	uint32_t at = (slot2_used + 7) & ~7u;

	if (!on || at + bytes > SLOT_BYTES)
		return 0;
	copy_texture(at, texels, bytes);
	slot2_used = at + bytes;
	return (2 * SLOT_BYTES + at) >> 3;
}

void map3d_texture_over(uint32_t address, const void *texels, uint32_t bytes)
{
	copy_texture((address << 3) - 2 * SLOT_BYTES, texels, bytes);
}

/* the hour's fade from the world's tint, 0xRRGGBB */
static int night_of(unsigned int world)
{
	int light =
		((world >> 16 & 255) + (world >> 8 & 255) + (world & 255)) / 3;
	int n = (NIGHT_FULL - light) * 16 / NIGHT_FULL;

	return n < 0 ? 0 : n > NIGHT_MOST ? NIGHT_MOST : n;
}

/* rgb brighter by what the night's fade takes away */
static unsigned int unfaded(unsigned int rgb)
{
	unsigned int out = 0;
	int shift;

	for (shift = 0; shift < 24; shift += 8) {
		int c = (int)(rgb >> shift & 255) * 16 / (16 - night);

		out |= (unsigned int)(c > 255 ? 255 : c) << shift;
	}
	return out;
}

int map3d_night(void)
{
	return on ? night : 0;
}

void map3d_indoors(void)
{
	indoors = true;
	night = 0;
	sky_on = false;
	set_fog(0);
}

void map3d_sky(int zone)
{
	indoors = false;
	sky_on = false;
	night = 0;
	if (!sky_zone(zone))
		set_fog(NO_SKY);
}

void map3d_weather(float hour, int weather)
{
	struct sky_light light;
	unsigned int c[SKY_COLOURS];
	float h[SKY_COLOURS];
	int i;
	const char *name = weather >= 0 && weather <
						   (int)(sizeof(weathers) /
							 sizeof(weathers[0])) ?
				   weathers[weather] :
				   "fine";

	if (indoors)
		return;
	night = 0;
	if (sky_lighting(hour, name, &light) ||
	    sky_lighting(hour, "fine", &light)) {
		night = night_of(light.world);
		set_fog(unfaded(light.fog));
	}
	sky_on = sky_at(hour, name, c, h) || sky_at(hour, "fine", c, h);
	if (!sky_on)
		return;
	for (i = 0; i < SKY_ROWS - 1; i++)
		sky_rgb[i] = unfaded(sky_colour(c, h, sky_up[i]));
	/* the far map fades to the fog's colour, so the sky ends in it */
	sky_rgb[SKY_ROWS - 1] = fog_rgb;
}

void map3d_scene_sky(void)
{
	int i;

	night = 0;
	/* the dusk of the opening's void, which the area's sky file lacks */
	for (i = 0; i < SKY_ROWS - 1; i++) {
		float k = sky_up[i] * 7.0f;
		unsigned int r = 0x2C - (unsigned int)(6 * k / 8);
		unsigned int g = 0x30 - (unsigned int)(8 * k / 8);
		unsigned int b = 0x4C - (unsigned int)(10 * k / 8);

		sky_rgb[i] = r << 16 | g << 8 | b;
	}
	sky_rgb[SKY_ROWS - 1] = sky_rgb[SKY_ROWS - 2];
	/* the void below the horizon is the same dusk */
	set_fog(sky_rgb[SKY_ROWS - 1]);
	sky_on = true;
}

void map3d_set_yaw(float degrees)
{
	yaw = fmodf(degrees, 360.0f);
	if (yaw < 0)
		yaw += 360.0f;
	set_axes();
	place_eye();
}

float map3d_yaw(void)
{
	return yaw;
}

void map3d_tilt(float degrees, int closer)
{
	pitch += degrees;
	if (pitch < PITCH_MIN)
		pitch = PITCH_MIN;
	if (pitch > PITCH_MAX)
		pitch = PITCH_MAX;
	away -= first_person ? 0 : closer;
	if (away < AWAY_MIN && !first_person)
		away = AWAY_MIN;
	if (away > AWAY_MAX)
		away = AWAY_MAX;
	set_axes();
	place_eye();
}

int map3d_near(void)
{
	return near_plane;
}

void map3d_set_near(int n)
{
	char text[8];

	near_plane = n;
	snprintf(text, sizeof(text), "%d", n);
	settings_set("near", text);
	log_line("3d: near %d\n", n);
}

bool map3d_wbuf(void)
{
	return w_buffer;
}

void map3d_set_wbuf(bool on)
{
	w_buffer = on;
	settings_set("wbuf", on ? "on" : "off");
	log_line("3d: %s buffer\n", on ? "W" : "Z");
}

void map3d_first(bool on)
{
	if (on == first_person)
		return;
	first_person = on;
	if (on) {
		away_kept = away;
		pitch_kept = pitch;
		away = 0;
		pitch = PITCH_MIN;
	} else {
		away = away_kept;
		pitch = pitch_kept;
	}
	set_axes();
	place_eye();
}

/* Sets the view's height by the tangent of its half, 4.12. */
static void set_view(int32_t tangent)
{
	float half = atanf(tangent / 4096.0f);

	tan_y = tangent;
	tan_x = tan_y * SCREEN_WIDTH / SCREEN_HEIGHT;
	sec_y = (int32_t)hypotf(4096, tan_y);
	sec_x = (int32_t)hypotf(4096, tan_x);
	view_focal = SCREEN_HEIGHT / 2 * 4096 / tan_y;
	view_angle = (int)(half / (float)M_PI * DEGREES_IN_CIRCLE);
}

void map3d_cut(const float eye_at[3], const float look[3], float focal)
{
	float f[3], far;
	int i;

	if (!eye_at) {
		if (!cut_on)
			return;
		cut_on = false;
		set_view(TAN_Y);
		set_axes();
		/* map3d_player() looks at the player again, and places us */
		return;
	}
	cut_on = true;
	for (i = 0; i < 3; i++) {
		f[i] = look[i] - eye_at[i];
		eye[i] = (int32_t)(eye_at[i] * 16);
		target[i] = (int32_t)(look[i] * 16);
		fine_eye[i] = (int32_t)(eye_at[i] * 256);
		fine_target[i] = (int32_t)(look[i] * 256);
	}
	far = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
	if (far > 0.001f)
		axes_from(atan2f(f[0], f[2]) * 180.0f / (float)M_PI,
			  asinf(f[1] / far) * 180.0f / (float)M_PI);
	/* a focal length of 240 is a view 90 degrees high */
	if (focal < 100.0f)
		focal = 100.0f;
	set_view((int32_t)(240.0f * 4096 / focal));
}

void map3d_start(int32_t pos[3])
{
	memcpy(pos, start, sizeof(start));
}

void map3d_camera(int16_t axes[9], int32_t origin[2], int *px_scale)
{
	memcpy(axes, axes12, sizeof(axes12));
	origin[0] = origin[1] = 0;
	*px_scale = 16 << 8;
}

bool map3d_camera_moved(void)
{
	static int32_t was[3], was_at[3];
	static float was_yaw, was_pitch;

	if (yaw == was_yaw && pitch == was_pitch &&
	    !memcmp(was, fine_eye, sizeof(was)) &&
	    !memcmp(was_at, fine_target, sizeof(was_at)))
		return false;
	memcpy(was_at, fine_target, sizeof(was_at));
	was_yaw = yaw;
	was_pitch = pitch;
	memcpy(was, fine_eye, sizeof(was));
	return true;
}

/* The first entry at or after (row, col), in the table's order. */
static int first_at(int row, int col)
{
	int lo = 0, hi = nentries;

	while (lo < hi) {
		int mid = (lo + hi) / 2;
		const struct entry *e = &entries[mid];

		if (e->row < row || (e->row == row && e->col < col))
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

/*
 * The box list e's triangles have their middles in, from its tile's middle,
 * and over more to each side. A list's height is its triangles' median,
 * anywhere in its band, and one on the edge of two may be of either.
 */
static struct group tile_box(const struct entry *e, int over)
{
	int band = floor_div(e->height, BAND) * BAND;
	bool edge = e->height == band;
	int high = edge ? BAND : BAND / 2, across = tile * 8 + over;
	int up = edge ? 0 : band + BAND / 2 - e->height;

	return (struct group){
		.mid = { 0, (int16_t)up, 0 },
		.half = { (int16_t)across, (int16_t)(high + over),
			  (int16_t)across },
	};
}

/* Keeps the box round loaded list c's groups in bounds. */
static void keep_bounds(int c, const struct entry *e)
{
	bool far = e >= &entries[nentries];
	int i, k, n = cache[c].ngroups;
	struct bounds *b;
	struct group tile_all;

	if (!bounds || !n)
		return;
	b = &bounds[e - entries - (far ? nentries : 0)];
	if (far && b->most[0] > b->least[0])
		return;
	tile_all = tile_box(e, 0);
	for (i = 0; i < 3; i++) {
		int least = INT16_MAX, most = INT16_MIN;

		for (k = 0; k < n; k++) {
			const struct group *g = &cache[c].groups[k];

			/* one a far copy has kept none of may be anywhere */
			if (!g->cost)
				g = &tile_all;
			if (g->mid[i] - g->half[i] < least)
				least = g->mid[i] - g->half[i];
			if (g->mid[i] + g->half[i] > most)
				most = g->mid[i] + g->half[i];
		}
		least = floor_div(least, 16);
		most = floor_div(most, 16) + 1;
		b->least[i] = (int8_t)(least < INT8_MIN ? INT8_MIN : least);
		b->most[i] = (int8_t)(most > INT8_MAX ? INT8_MAX : most);
	}
}

/*
 * Finds a loaded list's groups: how many, then each one's box and own
 * list. False if they do not fit what was loaded.
 */
static bool find_groups(int c, const struct entry *e, const uint32_t *list)
{
	uint32_t words = e->whole / 4, at = 1;
	int i, k, n = words ? (int)list[0] : 0;

	if (n > GROUPS)
		return false;
	cache[c].groups = malloc(sizeof(struct group) * (n + 1));
	if (!cache[c].groups)
		return false;
	for (k = 0; k < n; k++) {
		struct group *g = &cache[c].groups[k];
		const int16_t *box = (const int16_t *)&list[at + 1];

		if (at + 5 > words || at + 5 + list[at + 4] > words)
			return false;
		g->cost = (uint16_t)(list[at] >> 16);
		for (i = 0; i < 3; i++) {
			g->mid[i] = (int16_t)((box[i] + box[3 + i]) / 2);
			/* a little over, for the camera between units */
			g->half[i] = (int16_t)((box[3 + i] - box[i]) / 2 + 2);
		}
		g->list = &list[at + 4];
		at += 5 + list[at + 4];
	}
	cache[c].ngroups = n;
	keep_bounds(c, e);
	return true;
}

/* A place p (1/16 yalm) from the camera, along its axis k (1/16 yalm). */
static int32_t along(const int32_t p[3], int k)
{
	return ((p[0] - eye[0]) * axes12[k] + (p[1] - eye[1]) * axes12[k + 1] +
		(p[2] - eye[2]) * axes12[k + 2]) >>
	       12;
}

/*
 * A place p (1/256 yalm) from the camera's fine place, along its axis
 * k, in 4096ths of a yalm (f32).
 */
static int32_t along_fine(const int32_t p[3], int k)
{
	/* in 64 bits: a place across the zone is far from the camera */
	int64_t d = (int64_t)(p[0] - fine_eye[0]) * axes12[k] +
		    (int64_t)(p[1] - fine_eye[1]) * axes12[k + 1] +
		    (int64_t)(p[2] - fine_eye[2]) * axes12[k + 2];

	d >>= 8;
	return d > INT32_MAX ? INT32_MAX :
	       d < INT32_MIN ? INT32_MIN :
			       (int32_t)d;
}

/*
 * Whether a ball at mid, r from its middle (1/16 yalm), is in the
 * camera's view: in front of each of its four sides by less than r,
 * across that side (r over the side's cosine).
 */
static bool in_view_to(const int32_t mid[3], int32_t r, int32_t far)
{
	int32_t ahead = along(mid, 6), side = along(mid, 0);
	int32_t rise = along(mid, 3);
	int32_t wide = (ahead * tan_x >> 12) + (r * sec_x >> 12);
	int32_t high = (ahead * tan_y >> 12) + (r * sec_y >> 12);

	return ahead > NEAR - r && ahead < far + r && side > -wide &&
	       side < wide && rise > -high && rise < high;
}

static bool in_view(const int32_t mid[3], int32_t r)
{
	return in_view_to(mid, r, view_end);
}

/*
 * The view's sides, for boxes: each one's normal into the view, 4.12, the
 * same without signs, and how far past the camera it starts (1/16 yalm,
 * 4.12). The first faces ahead.
 */
#define SIDES 6
static struct side {
	int32_t n[3], size[3], from;
} sides[SIDES] DTCM_BSS;

/* Sets the sides from the camera's axes and lens. */
static void set_sides(void)
{
	int i, k;

	for (i = 0; i < 3; i++) {
		int32_t ahead = axes12[6 + i], side = axes12[i];
		int32_t rise = axes12[3 + i];

		sides[0].n[i] = ahead;
		sides[1].n[i] = -ahead;
		sides[2].n[i] = (ahead * tan_x >> 12) + side;
		sides[3].n[i] = (ahead * tan_x >> 12) - side;
		sides[4].n[i] = (ahead * tan_y >> 12) + rise;
		sides[5].n[i] = (ahead * tan_y >> 12) - rise;
		for (k = 0; k < SIDES; k++)
			sides[k].size[i] = abs(sides[k].n[i]);
	}
	sides[0].from = NEAR << 12;
	sides[1].from = -view_end * 4096;
}

/*
 * Whether any of group g's box may be in view, its tile's middle at from
 * the camera. A box wholly past one side is not: past the far one, the fog
 * hides it. Sets ahead to how far along the camera's forward it starts and
 * away to how far it is, its three ways added (1/16 yalm).
 */
static inline bool ARM_CODE box_in_view(const struct group *g,
					const int32_t at[3], int32_t *ahead,
					int32_t *away)
{
	int32_t x = at[0] + g->mid[0], y = at[1] + g->mid[1];
	int32_t z = at[2] + g->mid[2];
	int32_t w = g->half[0], h = g->half[1], l = g->half[2];
	const struct side *s;

	for (s = sides; s < &sides[SIDES]; s++) {
		int32_t lean = x * s->n[0] + y * s->n[1] + z * s->n[2];
		int32_t reach =
			w * s->size[0] + h * s->size[1] + l * s->size[2];

		if (lean + reach < s->from)
			return false;
		if (s == sides)
			*ahead = (lean - reach) >> 12;
	}
	*away = abs(x) + abs(y) + abs(z);
	return true;
}

/* Sets the matrix for a loaded list's tile, in the camera's space. */
static void tile_matrix(int c)
{
	const struct entry *e = &entries[cache[c].e];
	int32_t mid[3] = { (e->col * tile * 2 + tile) * 8, e->height,
			   (e->row * tile * 2 + tile) * 8 };
	m4x3 m;
	int k;

	/*
	 * the camera's space in yalms, x right, y up and z toward it: a unit
	 * of a vertex is 8 yalms
	 */
	for (k = 0; k < 3; k++) {
		m.m[k * 3] = axes12[k] * 8;
		m.m[k * 3 + 1] = axes12[3 + k] * 8;
		m.m[k * 3 + 2] = -axes12[6 + k] * 8;
	}
	/* to 1/4096 yalm: rounded less, tiles meet without cracks */
	mid[0] *= 16;
	mid[1] *= 16;
	mid[2] *= 16;
	m.m[9] = along_fine(mid, 0);
	m.m[10] = along_fine(mid, 3);
	m.m[11] = -along_fine(mid, 6);
	glLoadMatrix4x3(&m);
}

/*
 * the groups a frame draws: each one's slot in cache, the slot of its far
 * copy while that may stand in for it, else NO_SLOT, its number in both,
 * and how far it is in yalms, at most AWAYS - 1. order has them nearest
 * first, count how many are at each distance.
 */
#define NO_SLOT 0xFF
#define AWAYS 64
static struct near {
	uint8_t c, far, k, away;
} near[FRAME_GROUPS];
static uint16_t order[FRAME_GROUPS], count[AWAYS];
static int nnear;

/*
 * Puts group k of a list in near if it is in view, from the copy its
 * distance asks for or the one that is loaded: slot c, or f, its far
 * copy's, either of them -1 without one. Its tile's middle is at from the
 * camera.
 */
static inline void ARM_CODE gather_one(int c, int f, int k, const int32_t at[3])
{
	int from = c < 0 ? f : c;
	const struct group *g = &cache[from].groups[k];
	int32_t away, ahead = 0;
	uint8_t far = NO_SLOT;

	/* a far copy has kept none of some groups */
	if (!g->cost || nnear == FRAME_GROUPS)
		return;
	/* the geometry engine is slow: only the groups in view */
	if (!box_in_view(g, at, &ahead, &away))
		return;
	if (c >= 0 && f >= 0 && k < cache[f].ngroups) {
		if (ahead > FAR_FROM)
			from = f;
		else if (ahead > FAR_LEAST)
			far = (uint8_t)f;
	}
	cache[from].drawn = frame;
	if (!cache[from].groups[k].cost)
		return;
	away = away >> 4 < AWAYS ? away >> 4 : AWAYS - 1;
	near[nnear++] =
		(struct near){ (uint8_t)from, far, (uint8_t)k, (uint8_t)away };
	count[away]++;
}

/*
 * Puts list i's groups in mask that are in view in near. A town's frame
 * tests hundreds of them, so this is ARM code in the fast memory.
 */
static void ARM_CODE ITCM_CODE gather(int i, const uint64_t mask[2])
{
	int c = entries[i].slot, f = entries[i + nentries].slot, k, w;
	int any = c < 0 ? f : c, n = cache[any].ngroups;
	const struct entry *e = &entries[cache[any].e];
	const int32_t at[3] = { (e->col * tile * 2 + tile) * 8 - eye[0],
				e->height - eye[1],
				(e->row * tile * 2 + tile) * 8 - eye[2] };

	for (w = 0; w < GROUPS / 32; w++) {
		uint32_t bits = (uint32_t)(mask[w >> 1] >> ((w & 1) * 32));

		for (k = w * 32; bits && k < n; k++, bits >>= 1)
			if (bits & 1)
				gather_one(c, f, k, at);
	}
	/* a copy the view did without may make room for others */
	if (f < 0 || cache[f].drawn != frame)
		cache[any].drawn = frame;
}

/* Puts the groups gathered in order. */
static void arrange(void)
{
	int i, at = 0;

	for (i = 0; i < AWAYS; i++) {
		int n = count[i];

		count[i] = (uint16_t)at;
		at += n;
	}
	for (i = 0; i < nnear; i++)
		order[count[near[i].away]++] = (uint16_t)i;
}

/*
 * Takes far copies for groups nearer than FAR_FROM, the farthest first,
 * while the view costs more than left: a wall a little off its shape is
 * better than none.
 */
static void fit(int left)
{
	int i;

	for (i = 0; i < nnear; i++)
		left -= cache[near[i].c].groups[near[i].k].cost;
	for (i = nnear - 1; i >= 0 && left < 0; i--) {
		struct near *g = &near[order[i]];

		if (g->far == NO_SLOT)
			continue;
		left += cache[g->c].groups[g->k].cost;
		left -= cache[g->far].groups[g->k].cost;
		g->c = g->far;
		cache[g->c].drawn = frame;
	}
}

/* Sets the camera's lens: what is NEAR to FAR from it, in yalms. */
static void project(void)
{
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	gluPerspectivef32(view_angle, inttof32(SCREEN_WIDTH) / SCREEN_HEIGHT,
			  inttof32(NEAR) / 16, inttof32(FAR) / 16);
	glMatrixMode(GL_MODELVIEW);
}

/* the lists a frame draws, nearest first, and the one it wants loaded */
static struct {
	int n, best, far;
	/* the nearest list whose better copy is not loaded, or -1 */
	int better, better_far;
	uint16_t shown[CACHE];
	int32_t away[CACHE];
	uint64_t mask[CACHE][2];
} pick;

/* How far a list's tile is from the camera's target: yalms, squared. */
static int list_away(const struct entry *e)
{
	int dx = e->col * tile + tile / 2 - floor_div(target[0], 16);
	int dz = e->row * tile + tile / 2 - floor_div(target[2], 16);

	return dx * dx + dz * dz;
}

/*
 * The copy of list i, its middle at mid, that the view lacks, or -1. Its
 * groups near the camera need the list and those far off its far copy, so
 * one between needs both: the list first by the player, and past that its
 * far copy, which fills the view sooner.
 */
static int lacks(int i, const int32_t mid[3])
{
	int32_t ahead = along(mid, 6), reach = tile * 12;
	bool far = entries[i + nentries].whole != 0;
	bool whole = !far || ahead - reach <= FAR_FROM;

	far = far && ahead + reach > FAR_FROM && entries[i + nentries].slot < 0;
	whole = whole && entries[i].slot < 0;
	if (whole && (!far || list_away(&entries[i]) <= tile * tile))
		return i;
	return far ? i + nentries : -1;
}

/*
 * The box list i's groups are in, from its tile's middle: its own once a
 * copy has loaded, else the most it is likely to be.
 */
static struct group list_box(int i)
{
	const struct bounds *b = bounds ? &bounds[i] : NULL;
	struct group box = { 0 };
	int k;

	if (!b || b->most[0] <= b->least[0])
		return tile_box(&entries[i], LIST_OVER);
	for (k = 0; k < 3; k++) {
		box.mid[k] = (int16_t)((b->least[k] + b->most[k]) * 8);
		box.half[k] = (int16_t)((b->most[k] - b->least[k]) * 8);
	}
	return box;
}

/* Puts list i, its groups in mask, in the frame if it is in view. */
static void consider(int i, const uint64_t mask[2])
{
	const struct entry *e = &entries[i];
	const struct group box = list_box(i);
	int32_t at[3] = { (e->col * tile * 2 + tile) * 8 - eye[0],
			  e->height - eye[1],
			  (e->row * tile * 2 + tile) * 8 - eye[2] };
	int32_t mid[3] = { at[0] + eye[0], e->height, at[2] + eye[2] };
	int32_t ahead, away;
	int k, far = list_away(e), want;

	if (!box_in_view(&box, at, &ahead, &away))
		return;
	want = lacks(i, mid);
	if (e->slot < 0 && entries[i + nentries].slot < 0) {
		if (far < pick.far) {
			pick.far = far;
			pick.best = want < 0 ? i : want;
		}
		return;
	}
	if (want >= 0 && far < pick.better_far) {
		pick.better_far = far;
		pick.better = want;
	}
	if (pick.n == CACHE)
		return;
	/* the budget leaves out the far */
	for (k = pick.n++; k > 0 && pick.away[k - 1] > far; k--) {
		pick.shown[k] = pick.shown[k - 1];
		pick.away[k] = pick.away[k - 1];
		pick.mask[k][0] = pick.mask[k - 1][0];
		pick.mask[k][1] = pick.mask[k - 1][1];
	}
	pick.shown[k] = (uint16_t)i;
	pick.away[k] = far;
	pick.mask[k][0] = mask[0];
	pick.mask[k][1] = mask[1];
}

/* Puts the tiles round the place the camera looks at in the frame. */
static void consider_round(void)
{
	static const uint64_t every[2] = { UINT64_MAX, UINT64_MAX };
	int mx = floor_div(target[0], 16), mz = floor_div(target[2], 16);
	int c0 = floor_div(mx - FAR / 16, tile);
	int c1 = floor_div(mx + FAR / 16, tile);
	int row, i;

	for (row = floor_div(mz - FAR / 16, tile);
	     row <= floor_div(mz + FAR / 16, tile); row++) {
		for (i = first_at(row, c0);
		     i < nentries && entries[i].row == row &&
		     entries[i].col <= c1;
		     i++)
			consider(i, every);
	}
}

/* The copy of list i to read ahead, by its distance, or -1 with one loaded. */
static int first_copy(int i)
{
	const struct entry *e = &entries[i];
	int far = FAR_FROM / 16 + tile / 2;

	if (e->slot >= 0 || entries[i + nentries].slot >= 0)
		return -1;
	return entries[i + nentries].whole && list_away(e) > far * far ?
		       i + nentries :
		       i;
}

void map3d_view(void)
{
	/* the doors' cost is not known yet: the last frame's is near it */
	int i, left = fit_budget - leaves_cost - kept_last;

	if (!on)
		return;
	frame++;
	wanted = -1;
	leaves_cost = 0;
	/*
	 * the geometry engine still waiting to swap the last frame: once one
	 * frame is late, each next one would wait a frame for the FIFO, so
	 * this one is left out and the engine catches up
	 */
	behind = GFX_STATUS & GE_BUSY;
	if (behind) {
		skipped++;
		return;
	}
	pick.n = 0;
	pick.best = -1;
	pick.far = INT32_MAX;
	pick.better = -1;
	pick.better_far = INT32_MAX;
	project();
	set_sides();
	/* what the player's cell sees, or without one, all round */
	if (here >= 0) {
		for (i = 0; i < nsight; i++)
			if (sight[i].list < nentries)
				consider(sight[i].list, sight[i].groups);
	} else {
		consider_round();
	}
	wanted = pick.best;
	wanted_for = FOR_HOLE;
	if (wanted < 0) {
		wanted = pick.better;
		wanted_for = FOR_BETTER;
	}
	/* nothing in view to load: what the cell ahead sees, one a frame */
	if (wanted < 0)
		wanted_for = FOR_AHEAD;
	for (i = 0; wanted < 0 && ahead_cell >= 0 && i < nahead; i++)
		if (ahead[i].list < nentries)
			wanted = first_copy(ahead[i].list);
	nnear = 0;
	memset(count, 0, sizeof(count));
	for (i = 0; i < pick.n; i++)
		gather(pick.shown[i], pick.mask[i]);
	arrange();
	fit(left);
}

/*
 * Waits for the geometry engine to finish its commands. A wait that never
 * ends would freeze the game with nothing in the log, so it gives up and
 * counts it.
 */
static void ge_wait(void)
{
	int n = GE_WAIT_MOST;

	while ((GFX_STATUS & GE_BUSY) && --n)
		;
	if (!n)
		ge_stuck++;
}

/* whether the 3D engine's polygon or vertex memory is nearly full */
static bool engine_full(void)
{
	int polygons, vertices;
	int room = ROOM_LEFT + kept_cost;

	/* the counts are of what the engine has worked through */
	ge_wait();
	polygons = GFX_POLYGON_RAM_USAGE;
	vertices = GFX_VERTEX_RAM_USAGE;

	return polygons >= POLYGONS - room || vertices >= VERTICES - 3 * room;
}

/*
 * Sends the map's groups gathered, the nearest first, till the budget is
 * spent. It is last in the frame: what the 3D engine has no room for is
 * then the map's furthest, not a character.
 */
static void draw_map(void)
{
	int i, last = -1, left = BUDGET_MOST - leaves_cost - kept_cost;

	/* the compressed textures' colour pairs */
	GFX_PAL_FORMAT = MAP_PALETTE >> 4;
	for (i = 0; i < nnear; i++) {
		const struct near *at = &near[order[i]];
		const struct group *g = &cache[at->c].groups[at->k];

		/*
		 * fit() may take a far copy that kept none of the group, and
		 * an empty list would send the engine a DMA of the most words
		 */
		if (!g->cost)
			continue;
		if (g->cost > left) {
			frame_over_cost++;
			continue;
		}
		if (engine_full()) {
			frame_cut = nnear - i;
			for (; i < nnear; i++)
				frame_cut_cost +=
					cache[near[order[i]].c]
						.groups[near[order[i]].k]
						.cost;
			break;
		}
		if (at->c != last) {
			last = at->c;
			tile_matrix(last);
		}
		glCallList(g->list);
		left -= g->cost;
		if (g->cost > biggest_group)
			biggest_group = g->cost;
	}
	ge_wait();
	if (GFX_POLYGON_RAM_USAGE > most_map_polys)
		most_map_polys = GFX_POLYGON_RAM_USAGE;
	if (GFX_VERTEX_RAM_USAGE > most_map_verts)
		most_map_verts = GFX_VERTEX_RAM_USAGE;
	if (GFX_POLYGON_RAM_USAGE > POLYGONS || GFX_VERTEX_RAM_USAGE > VERTICES)
		over_frames++;
	glLoadIdentity();
}

/* The cell (an index in cells) under a place (1/16 yalm), or -1. */
static int cell_at(const int32_t p[3])
{
	int col = floor_div(p[0], cell_side);
	int row = floor_div(p[2], cell_side);
	int lo = 0, hi = ncells, best = -1, gap = INT32_MAX;

	while (lo < hi) {
		int mid = (lo + hi) / 2;

		if (cells[mid].row < row ||
		    (cells[mid].row == row && cells[mid].col < col))
			lo = mid + 1;
		else
			hi = mid;
	}
	/* the cell's level nearest the feet */
	for (; lo < ncells && cells[lo].row == row && cells[lo].col == col;
	     lo++) {
		if (abs(cells[lo].level - p[1]) < gap) {
			gap = abs(cells[lo].level - p[1]);
			best = lo;
		}
	}
	return best;
}

/*
 * Reads what cell k sees into out, *n of them. False, leaving them be,
 * if it cannot.
 */
static bool read_sight(int k, struct sight *out, int *n)
{
	static uint8_t raw[SIGHT_MOST * SIGHT_BYTES];
	const struct cell *c = &cells[k];
	uint8_t *packed;
	bool ok;
	int i;

	if (c->whole > sizeof(raw) || c->whole % SIGHT_BYTES)
		return false;
	if (!c->whole) {
		*n = 0;
		return true;
	}
	packed = malloc(c->n);
	ok = packed && !read_at(sights_at + c->at, c->n, packed) &&
	     lz11_size(packed, c->n) == c->whole &&
	     !lz11_decode(packed, c->n, raw);
	free(packed);
	if (!ok)
		return false;
	for (i = 0; i < (int)(c->whole / SIGHT_BYTES); i++) {
		out[i].list = (uint16_t)(raw[i * SIGHT_BYTES] |
					 raw[i * SIGHT_BYTES + 1] << 8);
		out[i].groups[0] = u64_at(raw + i * SIGHT_BYTES + 4);
		out[i].groups[1] = u64_at(raw + i * SIGHT_BYTES + 12);
	}
	*n = (int)(c->whole / SIGHT_BYTES);
	return true;
}

/*
 * Near a cell's edge, reads the cell over it ahead, so crossing needs
 * no read from the card.
 */
static void read_ahead(void)
{
	const int side = cell_side, near = cell_side / AHEAD_SHARE;
	int32_t p[3] = { player_at[0], player_at[1], player_at[2] };
	int x = p[0] - floor_div(p[0], side) * side;
	int z = p[2] - floor_div(p[2], side) * side;
	int k;

	/* the nearest edge, if near enough */
	if (x < near && x <= z && x <= side - z)
		p[0] -= near;
	else if (side - x < near && side - x <= z && side - x <= side - z)
		p[0] += near;
	else if (z < near)
		p[2] -= near;
	else if (side - z < near)
		p[2] += near;
	else
		return;
	k = cell_at(p);
	if (k < 0 || k == here || k == ahead_cell)
		return;
	if (read_sight(k, ahead, &nahead))
		ahead_cell = k;
}

bool map3d_has(const int32_t pos[3])
{
	int col, row, i;

	if (!on)
		return false;
	col = floor_div(pos[0] >> 8, tile);
	row = floor_div(pos[2] >> 8, tile);
	i = first_at(row, col);
	return i < nentries && entries[i].row == row && entries[i].col == col;
}

bool map3d_player(const int32_t pos[3])
{
	int i;

	for (i = 0; i < 3; i++)
		player_at[i] = pos[i] / 16;
	if (!cut_on) {
		for (i = 0; i < 3; i++)
			fine_target[i] = pos[i];
		target[0] = player_at[0];
		target[1] = player_at[1] - EYE;
		target[2] = player_at[2];
		fine_target[1] -= EYE * 16;
		place_eye();
	}
	if (on && ncells) {
		/* a cutscene sees what is seen from where it looks */
		int k = cell_at(cut_on ? target : player_at);

		/* off the cells: all round; a cell not read: the last one's */
		if (k < 0) {
			here = -1;
		} else if (k == ahead_cell) {
			memcpy(sight, ahead, sizeof(*ahead) * nahead);
			nsight = nahead;
			here = k;
			ahead_cell = -1;
		} else if (k != here && read_sight(k, sight, &nsight)) {
			here = k;
			late++;
		}
		if (!cut_on)
			read_ahead();
	}
	return on;
}

void map3d_project(const int32_t pos[3], int *x, int *y, int *depth)
{
	/* in 4096ths of a yalm, from the camera's fine place */
	int32_t ahead = along_fine(pos, 6), side, rise;

	*depth = ahead / 256;
	if (*depth < NEAR) {
		/* behind the camera: off the screen */
		*x = *y = -1024;
		return;
	}
	side = along_fine(pos, 0);
	rise = along_fine(pos, 3);
	*x = SCREEN_WIDTH / 2 + (int)((int64_t)side * view_focal / ahead);
	*y = SCREEN_HEIGHT / 2 - (int)((int64_t)rise * view_focal / ahead);
}

int map3d_scale(int depth)
{
	return depth < NEAR ? 0 : view_focal * 256 / depth;
}

bool map3d_close_up(void)
{
	return on && !cut_on && pulled < CLOSE_UP;
}

int32_t map3d_player_depth(void)
{
	return along(player_at, 6);
}

bool map3d_ready(void)
{
	return !on || wanted < 0 || wanted_for != FOR_HOLE;
}

uint32_t map3d_behind(void)
{
	uint32_t n = skipped;

	log_line("3d: at most %d polygons, %d vertices a frame\n", most_polys,
		 most_verts);
	log_line("3d: groups left out, most in a frame: %d over the cost, "
		 "%d after the engine was full (%d frames), %d pieces\n",
		 most_over_cost, most_cut, cut_frames, pieces_left);
	log_line("3d: after the map: %d polygons, %d vertices at most, %d "
		 "frames over the engine's limits, biggest group %d\n",
		 most_map_polys, most_map_verts, over_frames, biggest_group);
	log_line("3d: far copies' budget %d now, %d at the lowest\n",
		 fit_budget, fit_lowest);
	log_line(
		"3d: line buffer ran out in %d frames, %d lines at the fewest; memory overflowed in %d; view ends at %d now, %d at the nearest (1/16 yalm); engine stuck %d times\n",
		under_frames, fewest_lines, overflow_frames, view_end,
		view_end_lowest, ge_stuck);
	under_frames = overflow_frames = ge_stuck = 0;
	fewest_lines = 99;
	view_end_lowest = view_end;
	fit_lowest = fit_budget;
	log_line("3d: at %ld, %ld, %ld (1/16 yalm)\n", (long)player_at[0],
		 (long)player_at[1], (long)player_at[2]);
	log_line("3d: yaw %d, tilt %d, %d away, %d now, %lu cells read late\n",
		 (int)yaw, (int)pitch, away, pulled, (unsigned long)late);
	late = 0;
	most_polys = most_verts = 0;
	most_over_cost = most_cut = cut_frames = pieces_left = 0;
	most_map_polys = most_map_verts = over_frames = biggest_group = 0;
	skipped = 0;
	return n;
}

/*
 * Puts screen pixel (x, y) at depth (1/16 yalm) in the camera's space,
 * in yalms (f32): where the 3D engine draws it there.
 */
static void unproject(int x, int y, int32_t depth, int32_t out[3])
{
	out[0] = (int32_t)((int64_t)(x - SCREEN_WIDTH / 2) * depth * 256 /
			   view_focal);
	out[1] = (int32_t)((int64_t)(SCREEN_HEIGHT / 2 - y) * depth * 256 /
			   view_focal);
	out[2] = -depth * 256;
}

/* A corner of the sky at screen pixel (x, y), a vertex's unit 32 pixels. */
static void sky_corner(int x, int y, unsigned int rgb)
{
	glColor3b(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255);
	glVertex3v16((x - SCREEN_WIDTH / 2) * 128,
		     (SCREEN_HEIGHT / 2 - y) * 128, 0);
}

/* The sky behind the map, in bands across the screen. */
static void draw_sky(void)
{
	const int32_t px = SKY_AWAY * 8192 / view_focal;
	int32_t at[3];
	int i;

	if (!sky_on)
		return;
	unproject(SCREEN_WIDTH / 2, SCREEN_HEIGHT / 2, SKY_AWAY, at);
	glLoadIdentity();
	glTranslatef32(at[0], at[1], at[2]);
	glScalef32(px, px, inttof32(1));
	/* no POLY_FOG: the fog would paint it one colour */
	GFX_POLY_FORMAT = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(SKY_ID);
	GFX_TEX_FORMAT = 0;
	glBegin(GL_QUADS);
	for (i = 0; i + 1 < SKY_ROWS; i++) {
		sky_corner(0, sky_y[i], sky_rgb[i]);
		sky_corner(SCREEN_WIDTH, sky_y[i], sky_rgb[i]);
		sky_corner(SCREEN_WIDTH, sky_y[i + 1], sky_rgb[i + 1]);
		sky_corner(0, sky_y[i + 1], sky_rgb[i + 1]);
	}
	glEnd();
	glLoadIdentity();
}

/*
 * A piece wholly ahead that reaches past the far side is drawn shrunk
 * toward the eye until it ends at SHRUNK_TO. That shows it the same, in
 * the fog, but it may be drawn in front of a wall that stands before it.
 * A ship far off is seen so.
 */
static void shrink(m4x3 *m, int reach)
{
	int32_t ahead = -m->m[11], r = reach * 256, k;
	int i;

	if (ahead <= r || ahead + r <= inttof32(SHRUNK_TO) / 16)
		return;
	k = divf32(inttof32(SHRUNK_TO) / 16, ahead + r);
	for (i = 0; i < 12; i++)
		m->m[i] = mulf32(m->m[i], k);
}

/*
 * Loads the matrix of a list standing at pos, tipped by tilt about its
 * own z and then turned by angle, as the 3DS's RotateY(angle) then
 * RotateZ(tilt). A list that reaches reach (1/16 yalm) is shrunk when
 * far (shrink()); reach -1 draws it as it is.
 */
static void stand(const int32_t pos[3], int angle, int tilt, int reach)
{
	int32_t c = cosLerp(angle), s = sinLerp(angle);
	int32_t ct = cosLerp(tilt), st = sinLerp(tilt);
	/* the list's x, y and z in the world's */
	int32_t lx[3] = { (c * ct) >> 12, st, -((s * ct) >> 12) };
	int32_t ly[3] = { -((c * st) >> 12), ct, (s * st) >> 12 };
	int32_t lz[3] = { s, 0, c };
	m4x3 m;
	int k;

	/* as tile_matrix(), with each of the list's axes along the camera's */
	for (k = 0; k < 3; k++) {
		int32_t x = axes12[3 * k], y = axes12[3 * k + 1];
		int32_t z = axes12[3 * k + 2], sign = k == 2 ? -8 : 8;

		m.m[k] = sign * ((x * lx[0] + y * lx[1] + z * lx[2]) >> 12);
		m.m[3 + k] = sign * ((x * ly[0] + y * ly[1] + z * ly[2]) >> 12);
		m.m[6 + k] = sign * ((x * lz[0] + z * lz[2]) >> 12);
	}
	m.m[9] = along_fine(pos, 0);
	m.m[10] = along_fine(pos, 3);
	m.m[11] = -along_fine(pos, 6);
	if (reach >= 0)
		shrink(&m, reach);
	glLoadMatrix4x3(&m);
	GFX_PAL_FORMAT = MAP_PALETTE >> 4;
}

/*
 * The pieces go after the map, so a full frame loses them and not the
 * walls, and each only whole. A kept piece always goes: the map left it
 * room, as near as the engine's counts tell.
 */
static void draw_pieces(void)
{
	int i, k;

	pieces_drawn = 0;
	for (i = 0; i < npieces; i++) {
		/* the counts are of what the engine has worked through */
		ge_wait();
		if (!pieces[i].kept &&
		    (GFX_POLYGON_RAM_USAGE + pieces[i].cost > POLYGONS ||
		     GFX_VERTEX_RAM_USAGE + 3 * pieces[i].cost > VERTICES)) {
			pieces_left++;
			continue;
		}
		stand(pieces[i].pos, pieces[i].angle, pieces[i].tilt,
		      pieces[i].kept ? pieces[i].reach : -1);
		for (k = 0; k < pieces[i].n; k++)
			glCallList(pieces[i].lists[k].list);
		pieces_drawn++;
	}
}

/* Moves the far copies' budget after the map's groups went. */
static void fit_follow(void)
{
	if (frame_cut_cost) {
		fit_budget -= frame_cut_cost / 2;
		if (fit_budget < FIT_LEAST)
			fit_budget = FIT_LEAST;
	} else if (fit_budget < BUDGET && view_end == FAR &&
		   (GFX_RDLINES_COUNT & 63) >= LINES_EASY &&
		   GFX_POLYGON_RAM_USAGE < POLYGONS - FIT_ROOM &&
		   GFX_VERTEX_RAM_USAGE < VERTICES - 3 * FIT_ROOM) {
		fit_budget += FIT_CLIMB;
		if (fit_budget > BUDGET)
			fit_budget = BUDGET;
	}
	if (fit_budget < fit_lowest)
		fit_lowest = fit_budget;
}

/*
 * Reads how the last frame the engine drew went, and moves the view's end:
 * nearer when it ran low on lines or memory, or groups were left out with
 * the far copies' budget at its least, and back out when it has room.
 */
static void engine_faults(int polys, int verts)
{
	uint32_t control = GFX_CONTROL;
	int lines = GFX_RDLINES_COUNT & 63;
	bool under = (control & GL_COLOR_UNDERFLOW) || lines < LINES_LEAST;
	bool over = (control & GL_POLY_OVERFLOW) || polys > POLYGONS ||
		    verts > VERTICES;
	bool least = fit_budget <= FIT_LEAST;

	if (control & (GL_COLOR_UNDERFLOW | GL_POLY_OVERFLOW))
		GFX_CONTROL = control;
	if (lines < fewest_lines)
		fewest_lines = lines;
	if (under)
		under_frames++;
	if (control & GL_POLY_OVERFLOW)
		overflow_frames++;
	if (under || over || lines < LINES_LOW) {
		fit_budget -= FIT_FALL;
		if (fit_budget < FIT_LEAST)
			fit_budget = FIT_LEAST;
		if (fit_budget < fit_lowest)
			fit_lowest = fit_budget;
	}
	/* a band shows already: both at once */
	if (under || over || (least && (lines < LINES_LOW || frame_cut)))
		view_end -= REACH_IN;
	else if (lines >= LINES_EASY && !frame_cut &&
		 polys < POLYGONS - FIT_ROOM && verts < VERTICES - 3 * FIT_ROOM)
		view_end += REACH_OUT;
	if (view_end < REACH_LEAST)
		view_end = REACH_LEAST;
	if (view_end > FAR)
		view_end = FAR;
	if (view_end < view_end_lowest)
		view_end_lowest = view_end;
	/* the fog's place takes slow sums: only once it is off by a step */
	if (abs(view_end - fog_reach) >= REACH_IN ||
	    (view_end == FAR && fog_reach != FAR))
		place_fog();
}

void map3d_flush(void)
{
	if (on && !behind) {
		int polys, verts;

		frame_over_cost = frame_cut = frame_cut_cost = 0;
		draw_sky();
		draw_map();
		fit_follow();
		draw_pieces();
		polys = GFX_POLYGON_RAM_USAGE;
		verts = GFX_VERTEX_RAM_USAGE;
		if (polys > most_polys)
			most_polys = polys;
		if (verts > most_verts)
			most_verts = verts;
		if (frame_over_cost > most_over_cost)
			most_over_cost = frame_over_cost;
		if (frame_cut > most_cut)
			most_cut = frame_cut;
		if (frame_cut)
			cut_frames++;
		engine_faults(polys, verts);
		glFlush(w_buffer ? GL_WBUFFERING : 0);
	}
	npieces = 0;
	kept_last = kept_cost;
	kept_cost = 0;
}

void map3d_leaf(const uint32_t *list, int cost, const int32_t pos[3], int reach,
		int angle)
{
	int32_t mid[3] = { pos[0] >> 4, pos[1] >> 4, pos[2] >> 4 };

	if (!on || behind || !in_view(mid, reach) ||
	    leaves_cost + cost > BUDGET)
		return;
	leaves_cost += cost;
	stand(pos, angle, 0, -1);
	glCallList(list);
}

static void piece(const struct map3d_list *lists, int n, const int32_t pos[3],
		  int reach, int angle, int tilt, bool kept)
{
	int32_t mid[3] = { pos[0] >> 4, pos[1] >> 4, pos[2] >> 4 };
	int k, i = npieces;

	if (!on || behind || i == PIECES ||
	    !in_view_to(mid, reach, kept ? INT16_MAX : view_end))
		return;
	pieces[i].lists = lists;
	pieces[i].n = n;
	pieces[i].angle = angle;
	pieces[i].tilt = tilt;
	pieces[i].reach = reach;
	for (k = 0; k < 3; k++)
		pieces[i].pos[k] = pos[k];
	pieces[i].cost = 0;
	for (k = 0; k < n; k++)
		pieces[i].cost += lists[k].cost;
	pieces[i].kept = kept;
	if (kept)
		kept_cost += pieces[i].cost;
	npieces++;
}

void map3d_piece(const struct map3d_list *lists, int n, const int32_t pos[3],
		 int reach, int angle)
{
	piece(lists, n, pos, reach, angle, 0, false);
}

void map3d_piece_kept(const struct map3d_list *lists, int n,
		      const int32_t pos[3], int reach, int angle, int tilt)
{
	piece(lists, n, pos, reach, angle, tilt, true);
}

int map3d_pieces_drawn(void)
{
	return pieces_drawn;
}

void map3d_sprite(const struct map3d_sprite *s)
{
	int32_t depth = s->ghost ? GHOST_AWAY : s->depth, at[3];
	/*
	 * a unit of a vertex is a yalm and a picture's pixel 1/16 of one,
	 * shrunk with the copy as it comes nearer (f32)
	 */
	int32_t px = s->ghost ? inttof32(GHOST_AWAY) / s->depth :
		     s->flat  ? inttof32(s->depth) / view_focal :
				inttof32(1);
	/* a flat one's edges, off the pixels' own so that none is lost */
	int in = s->flat ? 256 / 4 : 0;
	int u0 = s->flip ? s->w : 0, u1 = s->flip ? 0 : s->w;
	int x0 = s->dx, x1 = s->dx + s->w, y0 = -s->dy, y1 = -s->dy - s->h;

	if (!on || behind || s->depth < NEAR)
		return;
	/* the feet, on the line from the camera through them */
	unproject(s->x, s->y, depth, at);
	glLoadIdentity();
	glTranslatef32(at[0], at[1], at[2]);
	glScalef32(px, px, px);
	GFX_POLY_FORMAT = POLY_ALPHA(s->alpha) | POLY_CULL_NONE |
			  POLY_ID(s->alpha == 31 ? SPRITE_ID : GHOST_ID);
	GFX_TEX_FORMAT = s->texture;
	GFX_PAL_FORMAT = s->palette;
	glColor3b(255, 255, 255);
	glBegin(GL_QUADS);
	glTexCoord2t16(u0 << 4, 0);
	glVertex3v16(x0 * 256 + in, y0 * 256 - in, 0);
	glTexCoord2t16(u1 << 4, 0);
	glVertex3v16(x1 * 256 + in, y0 * 256 - in, 0);
	glTexCoord2t16(u1 << 4, s->h << 4);
	glVertex3v16(x1 * 256 + in, y1 * 256 - in, 0);
	glTexCoord2t16(u0 << 4, s->h << 4);
	glVertex3v16(x0 * 256 + in, y1 * 256 - in, 0);
	glEnd();
	glLoadIdentity();
}

/* Whether the heap still has SPARE_BYTES in one piece. */
static bool heap_spared(void)
{
	void *spare = malloc(SPARE_BYTES);
	bool ok;

	/* or GCC takes the pair out and answers yes */
	__asm__ __volatile__("" : : "r"(spare) : "memory");
	ok = spare != NULL;
	free(spare);
	return ok;
}

/*
 * Lets one list go for e: the one drawn longest ago, or with all of them
 * in this frame, the farthest one that is farther than e. With only
 * stale, never one drawn in this frame. False when there is none.
 */
static bool let_go(const struct entry *e, bool stale)
{
	int i, old = -1, far = -1, most = list_away(e);

	for (i = 0; i < CACHE; i++) {
		if (cache[i].e < 0)
			continue;
		if (old < 0 || cache[i].drawn < cache[old].drawn)
			old = i;
		if (list_away(&entries[cache[i].e]) > most) {
			far = i;
			most = list_away(&entries[cache[i].e]);
		}
	}
	if (old >= 0 && cache[old].drawn != frame)
		far = old;
	else if (stale)
		far = -1;
	if (far < 0)
		return false;
	drop(far);
	return true;
}

/*
 * A free slot for e, and the memory to load it into, letting other lists
 * go until it fits. A list read ahead takes only what is free. When the
 * heap is short, only lists not in view go: freeing those in view may
 * not make room in one piece, and would leave no map at all.
 */
static bool make_room(const struct entry *e, int *c, uint8_t **packed,
		      uint32_t **list)
{
	uint32_t most = isDSiMode() ? CACHE_BYTES_DSI : CACHE_BYTES_DS;
	bool short_heap = false;

	for (;;) {
		int i, empty = -1;

		for (i = 0; i < CACHE; i++)
			if (cache[i].e < 0)
				empty = i;
		if (empty >= 0 && cache_bytes + e->whole <= most) {
			*packed = malloc(e->n);
			*list = malloc(e->whole);
			if (*packed && *list && heap_spared()) {
				*c = empty;
				return true;
			}
			free(*packed);
			free(*list);
			short_heap = true;
		}
		if (wanted_for == FOR_AHEAD ||
		    !let_go(e, short_heap || wanted_for == FOR_BETTER))
			return false;
	}
}

/*
 * Reads and unpacks a list. A read from a DSi's card can fail, or
 * come back wrong, once and be right the next time.
 */
static bool load_list(const struct entry *e, uint8_t *packed, uint32_t *list)
{
	const char *failed = NULL;
	int i;

	for (i = 0; i < READ_TRIES; i++) {
		if (i) {
			/* what the last try left buffered is not to be used */
			clearerr(file);
			fflush(file);
		}
		if (read_at(lists_at + e->at, e->n, packed))
			failed = "read";
		else if (lz11_size(packed, e->n) != e->whole)
			failed = "size";
		else if (lz11_decode(packed, e->n, (uint8_t *)list))
			failed = "unpack";
		else
			break;
	}
	if (failed)
		log_line("%s: list %d: %s failed, %d of %d tries\n", path,
			 wanted, failed, i, READ_TRIES);
	return i < READ_TRIES;
}

bool map3d_work(void)
{
	const struct entry *e;
	uint8_t *packed;
	uint32_t *list;
	int c;

	if (!on || wanted < 0)
		return false;
	e = &entries[wanted];
	if (!make_room(e, &c, &packed, &list)) {
		/* a hole its far copy, which is smaller, may still fill */
		if (wanted_for != FOR_HOLE || wanted >= nentries ||
		    !entries[wanted + nentries].whole)
			return false;
		wanted += nentries;
		e = &entries[wanted];
		if (!make_room(e, &c, &packed, &list))
			return false;
	}
	if (load_list(e, packed, list) && find_groups(c, e, list)) {
		DC_FlushRange(list, e->whole);
		cache[c].list = list;
		cache_bytes += e->whole;
		list = NULL;
	} else {
		/* kept empty, so it is not read again each frame */
		log_line("%s: list %d did not load\n", path, wanted);
		cache[c].ngroups = 0;
	}
	cache[c].e = wanted;
	entries[wanted].slot = (int16_t)c;
	cache[c].drawn = frame;
	free(packed);
	free(list);
	wanted = -1;
	return true;
}
