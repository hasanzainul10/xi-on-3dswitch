/* SPDX-License-Identifier: MIT */
/* The 3D map (map3d.h). mesh.bin's layout is in tools/mesh_nds.py. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/net/xinet.h"
#include "lz11.h"
#include "map3d.h"
#include "npc.h"
#include "page.h"
#include "pak.h"

#define HEAD 32
#define TABLE 16
#define ENTRY 24
/*
 * mesh.bin's flags: the zone is covered all over, a dungeon, and the
 * masks have a second row of turns, at COVER_PITCH
 */
#define FLAG_INDOOR 1
#define FLAG_COVER_ROW 2
/* a square not covered, and how far from its floor is still under it */
#define NOT_COVERED 0x7FFF
#define COVER_HEIGHT (3 * 16)
#define MAX_TILE 32
/* polygon ids: a sprite's, and the see-through copy's, which must differ */
#define SPRITE_ID 3
#define GHOST_ID 4
#define COMPASS_ID 5
/* the compass's half length, pixels */
#define COMPASS_SIZE 10
/* lists loaded at once, and a list's groups at most */
#define CACHE 64
#define CACHE_BYTES (512 * 1024)
#define GROUPS 32
/*
 * how far round the screen's middle tiles are looked for, yalms, and how
 * far past a tile's middle its triangles are taken to reach on screen,
 * pixels
 */
#define REACH 40
#define TILE_REACH 96
/* how far in front of and behind the player the camera sees, pixels */
#define DEPTH_RANGE 4096
#define DEPTH_FINE 16
/*
 * the camera's pitch, and under a roof, where it comes down and in:
 * degrees, and how many frames it takes to get there or back
 */
#define MAP_PITCH 30.0f
#define COVER_PITCH 15.0f
#define EASE_FRAMES 15
/*
 * under a roof (1/16 yalm): the camera looks at the player's chest, EYE
 * over their feet, from MARGIN under the roof, CAMERA_MIN to CAMERA_MAX
 * away, or CAMERA_AWAY where the roof is not known
 */
#define EYE 16
#define MARGIN 8
#define CAMERA_MIN 24
#define CAMERA_MAX 192
#define CAMERA_AWAY 96
/* the ground under the player kept on the screen, pixels */
#define FOOTING 8
/* a sprite in front is drawn this part of the way to the camera's nearest */
#define FRONT_SHARE 2
/* GXSTAT: the geometry engine is running commands */
#define GE_BUSY (1u << 27)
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
	/* its middle's height, 1/16 yalm */
	int32_t height;
	uint32_t at, n, whole;
	uint8_t kind;
};

/* a list's group: the turns it shows from, its box and its own list */
struct group {
	uint16_t mask;
	int16_t box[6];
	const uint32_t *list;
};

static char path[96];
/* mesh.bin, open while its zone is: a list is read with one seek */
static FILE *file;
static int samples, tile = 16, flags;
/* a place to stand, from mesh.bin */
static int32_t start[3];
static struct entry *entries;
static int nentries;
static uint32_t lists_at;
/* the tiles with covered squares, column and row each, and where */
static uint8_t *cover_index;
static int ncovered;
static uint32_t covered_at;
static int here_col = INT32_MIN, here_row;
static int16_t here[MAX_TILE * MAX_TILE * 2];
static bool here_covered;
static bool on;
/* the camera's turn and pitch, in degrees, the turn kept across zones */
static float yaw = 45.0f, pitch = MAP_PITCH;
static float axis[9];
static int16_t axes12[9];
/* the turn part of each tile's matrix: a unit of a vertex, 8 yalms */
static int32_t turn[9];
/*
 * the player: their depth and place (1/16 yalm), whether under a roof,
 * how far the camera is from them there, and how far it has come down
 */
static int32_t player_depth, player_y;
static int player_col, player_row;
static int32_t player_at[3];
static bool indoors;
static int camera_away = CAMERA_AWAY, ease;
/* the frame is left out, as the geometry engine is behind; how often */
static bool behind;
static uint32_t skipped;
/* the most polygons and vertices a frame had since map3d_behind() */
static int most_polys, most_verts;

static struct {
	int e;
	uint32_t *list;
	uint32_t drawn;
	int ngroups;
	struct group groups[GROUPS];
} cache[CACHE];
static uint32_t frame, cache_bytes;
/* the last view's corner and the depth it was drawn about */
static int at_x, at_y;
static int32_t at_depth;
/* the camera's nearest, pixels in front of the player */
static int near_now = DEPTH_RANGE;
/* the entry the last view wanted and did not have, or -1 */
static int wanted = -1;

static int16_t s16_at(const uint8_t *p)
{
	return (int16_t)(p[0] | p[1] << 8);
}

static uint32_t u32_at(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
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
		cache[i].list = NULL;
		cache[i].e = -1;
	}
	cache_bytes = 0;
}

static void drop(int c)
{
	if (cache[c].list)
		cache_bytes -= entries[cache[c].e].whole;
	free(cache[c].list);
	cache[c].list = NULL;
	cache[c].e = -1;
}

void map3d_close(void)
{
	if (!on)
		return;
	on = false;
	if (file)
		fclose(file);
	file = NULL;
	free_cache();
	free(entries);
	entries = NULL;
	nentries = 0;
	free(cover_index);
	cover_index = NULL;
	ncovered = 0;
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

static void start_3d(void)
{
	static bool done;

	if (!done) {
		done = true;
		glInit();
		glEnable(GL_TEXTURE_2D | GL_BLEND);
		glClearColor(0, 0, 0, 31);
		glClearPolyID(63);
		glClearDepth(GL_MAX_DEPTH);
		glViewport(0, 0, 255, 191);
	}
	REG_BG0CNT = BG_PRIORITY(3);
	REG_DISPCNT |= ENABLE_3D | DISPLAY_BG0_ACTIVE;
	vramSetBankF(VRAM_F_TEX_PALETTE);
}

/* Reads the lists' table and the covered tiles' index. */
static int read_tables(uint32_t at)
{
	uint8_t head[TABLE], *table;
	int i;

	if (read_at(at, TABLE, head))
		return -1;
	nentries = (int)u32_at(head);
	lists_at = u32_at(head + 4) + (uint32_t)nentries * ENTRY;
	ncovered = (int)u32_at(head + 8);
	covered_at = u32_at(head + 12);
	table = malloc((size_t)nentries * ENTRY);
	entries = malloc(sizeof(*entries) * nentries);
	cover_index = ncovered ? malloc((size_t)ncovered * 4) : NULL;
	if (!table || !entries || (ncovered && !cover_index) ||
	    read_at(u32_at(head + 4), (uint32_t)nentries * ENTRY, table) ||
	    (ncovered &&
	     read_at(covered_at, (uint32_t)ncovered * 4, cover_index))) {
		log_line("%s: no room for its %d lists\n", path, nentries);
		free(table);
		return -1;
	}
	for (i = 0; i < nentries; i++) {
		const uint8_t *p = table + i * ENTRY;

		entries[i].col = s16_at(p);
		entries[i].row = s16_at(p + 2);
		entries[i].height = (int32_t)u32_at(p + 4);
		entries[i].at = u32_at(p + 8);
		entries[i].n = u32_at(p + 12);
		entries[i].whole = u32_at(p + 16);
		entries[i].kind = p[20];
	}
	free(table);
	return 0;
}

int map3d_open(const char *dir)
{
	uint8_t head[HEAD];
	uint32_t tex_bytes;
	uint64_t t = xi_ms();
	int i;

	map3d_close();
	snprintf(path, sizeof(path), "%s/mesh.bin", dir);
	file = fopen(path, "rb");
	if (read_at(0, HEAD, head) || memcmp(head, "XN3D", 4) ||
	    s16_at(head + 4) != 9) {
		if (file)
			fclose(file);
		file = NULL;
		return -1;
	}
	samples = s16_at(head + 6);
	tex_bytes = u32_at(head + 12);
	for (i = 0; i < 3; i++)
		start[i] = (int32_t)u32_at(head + 16 + 4 * i);
	flags = s16_at(head + 28);
	tile = s16_at(head + 30);
	here_col = INT32_MIN;
	indoors = false;
	ease = 0;
	pitch = MAP_PITCH;
	wanted = -1;
	for (i = 0; i < CACHE; i++)
		cache[i].e = -1;
	if (samples < 1 || samples > 16 || tile < 1 || tile > MAX_TILE ||
	    read_tables(HEAD + tex_bytes) || load_textures(tex_bytes)) {
		log_line("%s: did not open\n", path);
		fclose(file);
		file = NULL;
		free(entries);
		entries = NULL;
		free(cover_index);
		cover_index = NULL;
		return -1;
	}
	on = true;
	map3d_set_yaw(yaw);
	start_3d();
	log_line("%s: %d lists, %d tiles covered, %lu KB of textures, %lu ms\n",
		 path, nentries, ncovered, (unsigned long)(tex_bytes >> 10),
		 (unsigned long)(xi_ms() - t));
	return 0;
}

/* Sets the camera's axes and the tiles' turn from yaw and pitch. */
static void set_axes(void)
{
	float t, p = pitch * (float)M_PI / 180.0f;
	float sp = sinf(p), cp = cosf(p), st, ct;
	int i;

	t = yaw * (float)M_PI / 180.0f;
	st = sinf(t);
	ct = cosf(t);
	/* right, up and forward, as tools/sprite_nds.camera_basis() */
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
	for (i = 0; i < 3; i++) {
		turn[i * 3] = (int32_t)(axis[i] * 128 * 4096);
		turn[i * 3 + 1] = (int32_t)(-axis[3 + i] * 128 * 4096);
		turn[i * 3 + 2] = (int32_t)(-axis[6 + i] * 128 * 4096);
	}
}

void map3d_set_yaw(float degrees)
{
	yaw = fmodf(degrees, 360.0f);
	if (yaw < 0)
		yaw += 360.0f;
	set_axes();
}

int map3d_rise(void)
{
	return (int)(256 * tanf(pitch * (float)M_PI / 180.0f));
}

int map3d_fall(void)
{
	return (int)(256 / tanf(pitch * (float)M_PI / 180.0f));
}

float map3d_yaw(void)
{
	return yaw;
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

static int cached(int e)
{
	int i;

	for (i = 0; i < CACHE; i++) {
		if (cache[i].e == e)
			return i;
	}
	return -1;
}

/*
 * Finds a loaded list's groups: how many, then each one's turns, box
 * and own list. False if they do not fit what was loaded.
 */
static bool find_groups(int c, const struct entry *e, const uint32_t *list)
{
	uint32_t words = e->whole / 4, at = 1;
	int k, n = words ? (int)list[0] : 0;

	if (n > GROUPS)
		return false;
	for (k = 0; k < n; k++) {
		struct group *g = &cache[c].groups[k];
		const int16_t *box = (const int16_t *)&list[at + 1];

		if (at + 5 > words || at + 5 + list[at + 4] > words)
			return false;
		g->mask = (uint16_t)list[at];
		memcpy(g->box, box, sizeof(g->box));
		g->list = &list[at + 4];
		at += 5 + list[at + 4];
	}
	cache[c].ngroups = n;
	return true;
}

/* p (1/16 yalm) along axis k of the camera, in pixels */
static int32_t along(const int32_t p[3], int k)
{
	return (p[0] * axes12[k] + p[1] * axes12[k + 1] +
		p[2] * axes12[k + 2]) >>
	       12;
}

/* Whether a tile's list may show on a screen from (x, y). */
static bool entry_shows(const struct entry *e, int x, int y)
{
	int32_t mid[3], r = tile * 12 + TILE_REACH;

	mid[0] = (e->col * tile * 2 + tile) * 8;
	mid[1] = e->height;
	mid[2] = (e->row * tile * 2 + tile) * 8;
	x = along(mid, 0) - x;
	y = -along(mid, 3) - y;
	return x > -r && x < SCREEN_WIDTH + r && y > -r &&
	       y < SCREEN_HEIGHT + r;
}

/* Whether a group's box shows on a screen from (x, y). */
static bool group_shows(const struct entry *e, const struct group *g, int x,
			int y)
{
	int32_t mid[3], r;

	mid[0] = (e->col * tile * 2 + tile) * 8 + (g->box[0] + g->box[3]) / 2;
	mid[1] = e->height + (g->box[1] + g->box[4]) / 2;
	mid[2] = (e->row * tile * 2 + tile) * 8 + (g->box[2] + g->box[5]) / 2;
	r = (g->box[3] - g->box[0] + g->box[4] - g->box[1] + g->box[5] -
	     g->box[2]) /
	    2;
	x = along(mid, 0) - x;
	y = -along(mid, 3) - y;
	return x > -r && x < SCREEN_WIDTH + r && y > -r &&
	       y < SCREEN_HEIGHT + r;
}

/* The bits of the turns sampled either side of the camera's. */
static unsigned int turn_bits(void)
{
	float step = 360.0f / samples, t = yaw - 45.0f;
	unsigned int bits;
	int a;

	if (t < 0)
		t += 360.0f;
	a = (int)(t / step) % samples;
	bits = 1u << a | 1u << ((a + 1) % samples);
	/* coming down, what shows from the lower pitch too */
	if (flags & FLAG_COVER_ROW && ease)
		bits |= bits << samples;
	return bits;
}

/* Draws a loaded list's groups that show. */
static void draw(int c, int x, int y, unsigned int bits)
{
	const struct entry *e = &entries[cache[c].e];
	int32_t mid[3];
	m4x3 m;
	int k;

	mid[0] = (e->col * tile * 2 + tile) * 8;
	mid[1] = e->height;
	mid[2] = (e->row * tile * 2 + tile) * 8;
	memcpy(m.m, turn, sizeof(turn));
	m.m[9] = inttof32(along(mid, 0) - x);
	m.m[10] = inttof32(-along(mid, 3) - y);
	m.m[11] = inttof32(at_depth - along(mid, 6));
	glLoadMatrix4x3(&m);
	for (k = 0; k < cache[c].ngroups; k++) {
		const struct group *g = &cache[c].groups[k];

		/* the geometry engine is slow: only the groups that show */
		if (g->mask & bits && group_shows(e, g, x, y))
			glCallList(g->list);
	}
	cache[c].drawn = frame;
}

/*
 * Sets the projection: the camera sees near pixels in front of the
 * player, zoom (256 for 1) of the map's pixels a screen pixel. The whole
 * matrix is DEPTH_FINE times glOrthof32()'s: the same picture, with w
 * DEPTH_FINE, so depths keep DEPTH_FINE times the steps and surfaces
 * close together do not fight.
 */
static void project(int near, int zoom)
{
	int32_t w = SCREEN_WIDTH * 256 / zoom, h = SCREEN_HEIGHT * 256 / zoom;
	int32_t depth = DEPTH_RANGE + near;
	m4x4 m = { { 0 } };

	m.m[0] = inttof32(2 * DEPTH_FINE) / w;
	m.m[5] = -inttof32(2 * DEPTH_FINE) / h;
	m.m[10] = -inttof32(2 * DEPTH_FINE) / depth;
	m.m[12] = -inttof32(DEPTH_FINE);
	m.m[13] = inttof32(DEPTH_FINE);
	m.m[14] = -(int32_t)((int64_t)inttof32(DEPTH_FINE) *
			     (DEPTH_RANGE - near) / depth);
	m.m[15] = inttof32(DEPTH_FINE);
	glMatrixMode(GL_PROJECTION);
	glLoadMatrix4x4(&m);
	glMatrixMode(GL_MODELVIEW);
}

void map3d_view(int x, int y, int zoom)
{
	static uint8_t shown[CACHE];
	unsigned int bits;
	int32_t mid[3];
	int row, col, i, c, n = 0, best = -1, far = INT32_MAX;
	int c0, c1, r0, r1, mx, mz;

	if (!on)
		return;
	frame++;
	wanted = -1;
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
	at_x = x;
	at_y = y;
	at_depth = player_depth;
	/* the place at the screen's middle, at the player's depth, 1/16 yalm */
	for (i = 0; i < 3; i++)
		mid[i] = (int32_t)((x + SCREEN_WIDTH / 2) * axis[i] -
				   (y + SCREEN_HEIGHT / 2) * axis[3 + i] +
				   at_depth * axis[6 + i]);
	mx = mid[0] / 16;
	mz = mid[2] / 16;
	c0 = floor_div(mx - REACH, tile);
	c1 = floor_div(mx + REACH, tile);
	r0 = floor_div(mz - REACH, tile);
	r1 = floor_div(mz + REACH, tile);
	for (row = r0; row <= r1; row++) {
		for (i = first_at(row, c0);
		     i < nentries && entries[i].row == row &&
		     entries[i].col <= c1;
		     i++) {
			int dx, dz;

			if (!entry_shows(&entries[i], x, y))
				continue;
			c = cached(i);
			if (c >= 0) {
				shown[n++] = (uint8_t)c;
				continue;
			}
			col = entries[i].col;
			dx = (col * tile + tile / 2) - mx;
			dz = (row * tile + tile / 2) - mz;
			if (dx * dx + dz * dz < far) {
				far = dx * dx + dz * dz;
				best = i;
			}
		}
	}
	wanted = best;
	bits = turn_bits();
	/* under a roof, what is nearer than the camera is behind it */
	near_now =
		DEPTH_RANGE - (DEPTH_RANGE - camera_away) * ease / EASE_FRAMES;
	/* the compressed textures' colour pairs */
	GFX_PAL_FORMAT = MAP_PALETTE >> 4;
	project(near_now, zoom);
	for (i = 0; i < n; i++)
		draw(shown[i], x, y, bits);
	glLoadIdentity();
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

/* Reads the covered squares of the tile at (col, row), if it has any. */
static void enter(int col, int row)
{
	int lo = 0, hi = ncovered;

	here_col = col;
	here_row = row;
	here_covered = false;
	while (lo < hi) {
		int mid = (lo + hi) / 2;
		const uint8_t *c = cover_index + mid * 4;
		int r = s16_at(c + 2), cc = s16_at(c);

		if (r < row || (r == row && cc < col))
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo == ncovered || s16_at(cover_index + lo * 4) != col ||
	    s16_at(cover_index + lo * 4 + 2) != row)
		return;
	here_covered =
		!read_at(covered_at + ncovered * 4 + lo * tile * tile * 4,
			 tile * tile * 4, here);
}

/*
 * Whether a place (1/256 yalm) is on a covered square, near its floor,
 * and the roof over it (1/16 yalm, NOT_COVERED where it is not known).
 */
static bool covered(const int32_t pos[3], int *roof)
{
	int sx = floor_div(pos[0], 256), sz = floor_div(pos[2], 256);
	int col = floor_div(sx, tile), row = floor_div(sz, tile), k;

	if (col != here_col || row != here_row)
		enter(col, row);
	*roof = NOT_COVERED;
	if (!here_covered)
		return false;
	k = ((sz - row * tile) * tile + (sx - col * tile)) * 2;
	*roof = here[k + 1];
	return here[k] != NOT_COVERED &&
	       abs(pos[1] / 16 - here[k]) <= COVER_HEIGHT;
}

/*
 * How far the camera stands from the player under a roof (1/16 yalm):
 * where its line to their chest passes MARGIN under the roof.
 */
static int away_under(int roof)
{
	float up = sinf(COVER_PITCH * (float)M_PI / 180.0f);
	int room = player_y - roof - EYE - MARGIN, away;

	if (roof == NOT_COVERED || room <= 0)
		return roof == NOT_COVERED ? CAMERA_AWAY : CAMERA_MIN;
	away = (int)(room / up);
	return away < CAMERA_MIN ? CAMERA_MIN :
	       away > CAMERA_MAX ? CAMERA_MAX :
				   away;
}

bool map3d_player(const int32_t pos[3])
{
	int roof = NOT_COVERED, was = ease;
	bool under;

	player_y = pos[1] / 16;
	player_at[0] = pos[0] / 16;
	player_at[1] = player_y;
	player_at[2] = pos[2] / 16;
	if (!on)
		return false;
	player_col = floor_div(pos[0] >> 8, tile);
	player_row = floor_div(pos[2] >> 8, tile);
	under = covered(pos, &roof);
	if ((flags & FLAG_INDOOR || under) != indoors) {
		indoors = !indoors;
		log_line("3d: %s\n", indoors ? "covered" : "open");
	}
	if (indoors)
		camera_away = away_under(roof);
	if (indoors && ease < EASE_FRAMES)
		ease++;
	else if (!indoors && ease > 0)
		ease--;
	if (ease != was) {
		pitch = MAP_PITCH -
			(MAP_PITCH - COVER_PITCH) * ease / EASE_FRAMES;
		set_axes();
	}
	player_depth = along(player_at, 6);
	return ease != was;
}

int map3d_lift(int zoom)
{
	float slope = tanf(pitch * (float)M_PI / 180.0f);
	int lift = SCREEN_HEIGHT / 2 * 256 / zoom - (int)(camera_away * slope) -
		   FOOTING;

	return lift > 0 ? lift * ease / EASE_FRAMES : 0;
}

bool map3d_covered(void)
{
	return on && indoors;
}

int32_t map3d_player_depth(void)
{
	return player_depth;
}

uint32_t map3d_behind(void)
{
	uint32_t n = skipped;

	log_line("3d: at most %d polygons, %d vertices a frame\n", most_polys,
		 most_verts);
	log_line("3d: at %ld, %ld, %ld (1/16 yalm), yaw %d\n",
		 (long)player_at[0], (long)player_at[1], (long)player_at[2],
		 (int)yaw);
	most_polys = most_verts = 0;
	skipped = 0;
	return n;
}

/* A north arrow in the top screen's corner, turned with the camera. */
static void compass(void)
{
	/* north on the screen, along the ground */
	int nx = -axes12[2] * COMPASS_SIZE / 4096;
	int ny = -axes12[8] * COMPASS_SIZE / 4096;
	int x = SCREEN_WIDTH - COMPASS_SIZE - 4, y = COMPASS_SIZE + 4;

	project(near_now, 256);
	glPushMatrix();
	glTranslatef32(0, 0, inttof32(near_now - 1));
	glScalef32(inttof32(256), inttof32(256), inttof32(-256));
	GFX_POLY_FORMAT = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(COMPASS_ID);
	GFX_TEX_FORMAT = 0;
	glBegin(GL_TRIANGLES);
	/* the north half red, the south half white */
	glColor3b(255, 60, 40);
	glVertex3v16((x + nx) * 16, (y + ny) * 16, 0);
	glVertex3v16((x - ny / 3) * 16, (y + nx / 3) * 16, 0);
	glVertex3v16((x + ny / 3) * 16, (y - nx / 3) * 16, 0);
	glColor3b(240, 240, 240);
	glVertex3v16((x - nx) * 16, (y - ny) * 16, 0);
	glVertex3v16((x - ny / 3) * 16, (y + nx / 3) * 16, 0);
	glVertex3v16((x + ny / 3) * 16, (y - nx / 3) * 16, 0);
	glEnd();
	glPopMatrix(1);
}

void map3d_flush(void)
{
	if (on && !behind) {
		int polys = GFX_POLYGON_RAM_USAGE;
		int verts = GFX_VERTEX_RAM_USAGE;

		if (polys > most_polys)
			most_polys = polys;
		if (verts > most_verts)
			most_verts = verts;
		compass();
		glFlush(0);
	}
}

void map3d_sprite(const struct map3d_sprite *s)
{
	/* rows from the top, the feet and the bottom, and their depths */
	int ys[3] = { s->top, s->top + s->feet, s->top + s->h };
	int32_t ds[3] = { s->depth - s->feet * s->rise / 256,
			  s->depth,
			  s->depth - (s->h - s->feet) * s->fall / 256 };
	int x0 = (s->left - at_x) * 16, x1 = (s->left + s->w - at_x) * 16;
	int u0 = s->flip ? s->w : 0, u1 = s->flip ? 0 : s->w;
	int i;

	if (!on || behind)
		return;
	glPushMatrix();
	if (s->front)
		glTranslatef32(0, 0,
			       inttof32(near_now - near_now / FRONT_SHARE));
	glScalef32(inttof32(256), inttof32(256), inttof32(-256));
	GFX_POLY_FORMAT = POLY_ALPHA(s->alpha) | POLY_CULL_NONE |
			  POLY_ID(s->alpha == 31 ? SPRITE_ID : GHOST_ID);
	GFX_TEX_FORMAT = s->texture;
	GFX_PAL_FORMAT = s->palette;
	glColor3b(255, 255, 255);
	glBegin(GL_QUADS);
	for (i = 0; i < 2; i++) {
		int y0 = (ys[i] - at_y) * 16, y1 = (ys[i + 1] - at_y) * 16;
		int z0 = (ds[i] - at_depth) * 16;
		int z1 = (ds[i + 1] - at_depth) * 16;
		int t0 = (ys[i] - s->top) << 4, t1 = (ys[i + 1] - s->top) << 4;

		glTexCoord2t16(u0 << 4, t0);
		glVertex3v16(x0, y0, z0);
		glTexCoord2t16(u1 << 4, t0);
		glVertex3v16(x1, y0, z0);
		glTexCoord2t16(u1 << 4, t1);
		glVertex3v16(x1, y1, z1);
		glTexCoord2t16(u0 << 4, t1);
		glVertex3v16(x0, y1, z1);
	}
	glEnd();
	glPopMatrix(1);
}

bool map3d_work(void)
{
	const struct entry *e;
	uint8_t *packed;
	uint32_t *list;
	int i, c;

	if (!on || wanted < 0)
		return false;
	e = &entries[wanted];
	/* room for it, by letting go of those drawn longest ago */
	for (;;) {
		int empty = -1, old = -1;

		for (i = 0; i < CACHE; i++) {
			if (cache[i].e < 0)
				empty = i;
			else if (old < 0 || cache[i].drawn < cache[old].drawn)
				old = i;
		}
		if (empty >= 0 && cache_bytes + e->whole <= CACHE_BYTES) {
			c = empty;
			break;
		}
		if (old < 0 || cache[old].drawn == frame)
			return false;
		drop(old);
	}
	packed = malloc(e->n);
	list = malloc(e->whole);
	if (packed && list && !read_at(lists_at + e->at, e->n, packed) &&
	    lz11_size(packed, e->n) == e->whole &&
	    !lz11_decode(packed, e->n, (uint8_t *)list) &&
	    find_groups(c, e, list)) {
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
	cache[c].drawn = frame;
	free(packed);
	free(list);
	wanted = -1;
	return true;
}
