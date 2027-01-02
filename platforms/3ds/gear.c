/*
 * Characters put together on the console from their race and Look, out
 * of tools/gear3ds.py's files: tables.bin says which gear files a Look
 * wears (tools/xifiles.py), gear.pak holds each file's piece, and a race
 * file holds the skeleton and the idle, walk and run, each in layers.
 *
 * A kind (a race and a Look) is made once and shared by every character
 * that looks the same. Its pieces' geometry is kept in linear memory,
 * where the GPU draws it in place, and their textures are shared by
 * their hash. The classes any of its pieces hides are left out
 * of all of them, and each motion takes each bone from the last layer
 * that moves it: a layer that moves a bone with a scale counts only for
 * the bones a weapon hangs from and their parents (tools/char3ds.py).
 * A character plays one motion at a time, from its start when it changes,
 * and eases out of the one before over BLEND seconds.
 *
 * The card is read on a thread of its own (battle_reader), as the
 * sound's and the effects' readers keep it busy for a second or more:
 * the main thread asks for a piece or a model and goes on, and a
 * character is made once all it needs is read. Emotes, fishing and
 * synthesis's endings are in each race's extra file (race/<r>.xe), read
 * a motion at a time when one first plays and posed from its tracks, as
 * they play seldom and expanded they would take a lot of memory.
 *
 * Posing and drawing are anim.c's: a far version past 10 units and a
 * farther one past 20, the nearest MAX_DRAWN, posing before the frame.
 */
#include "datadir.h"
#include "gear.h"
#include "normals.h"
#include "iolock.h"
#include "page.h"

#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VERTEX 44
#define TICKS 30.0f
#define REACH 2.5f
#define TALL 2.0f /* a body's height, above its feet */
#define AFAR 10.0f
#define AFARTHER 20.0f
#define MAX_DRAWN 60
/*
 * the characters in full that are nearest: those past them drawn as
 * the farther ones are, as a crowd's draws outlast the frame
 */
#define FULL_MOST 8
/*
 * A piece reaching past this from its bones (piece_size()) is a large
 * model. It changes to its simplified versions that many times farther
 * away, and is not counted among the FULL_MOST: simplifying drops whole
 * parts of a model made of many small ones, such as a tree.
 */
#define LOD_SIZE 1.5f
#define MAX_BONES 128
#define SAME_GROUP 0x100
#define SLOTS 9
#define RACES 8
/*
 * the bodies a Look's race gives: the eight races, then a child's (the
 * Look's race 29 to 31) as 9 to 11 (tools/xifiles.py)
 */
#define BODIES 11
#define FIRST_CHILD 29
#define GROUPS 6
#define LAYERS 4
#define OUT 0
#define NEAR 1
#define CHARS 256
#define KINDS 128
/* the scale the game draws a race at, where the replay scenes showed one */
#define GALKA_SCALE 0.96f
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define PIECE_TEXTURES 24
#define NORMALS_DONE 0xFFFFFFFFu
#define NORMALS_RETRY 120 /* frames, when there was no memory for them */

struct gear_tex {
	u32 hash, format, width, height, levels, offset, bytes;
};

struct gear_batch {
	u32 tex, cls, flags, verts, indices, voff, ioff, slots, soff;
};

struct piece {
	u32 number;
	u8 *blob;
	u32 hides, bones[4], ntex, count[3];
	const struct gear_batch *batch;
	const u8 *geo;
	struct piece *next;
	u32 drawn; /* the frame it was last drawn in */
	float size; /* piece_size() */
	/* the frame to work its normals out from, or NORMALS_DONE */
	u32 normals;
	/* the textures, shared (a gear file has three, a model up to 22) */
	u16 tex[PIECE_TEXTURES]; /* each one's place in g_tex, plus one */
};

struct layer {
	u32 frames;
	int moves; /* 0 for an empty layer */
	const u8 *kinds;
	const u8 **bone; /* each bone's track, NULL when not moved */
};

/*
 * A track's flags (tools/gear3ds.py): a part with its flag is there each
 * frame, else once; SCALE_ONE has no scale, as it is 1
 */
#define EACH_ROTATION 1
#define EACH_OFFSET 2
#define EACH_SCALE 4
#define SCALE_ONE 8
#define RACE_MAGIC "XR3R0003"

struct motion {
	u32 frames;
	float speed;
	struct layer layer[LAYERS];
};

struct race {
	u8 *blob;
	u32 nbones;
	const u32 *parents;
	const float *rest;
	u32 nmotions; /* a model's race file has more than a player race's */
	struct motion motion[GEAR_MOTIONS];
};

struct kind {
	int race; /* 0 for a model */
	int model; /* -1 for gear */
	const struct race *r;
	u16 look[SLOTS];
	struct piece *piece[SLOTS];
	u32 hidden;
	/*
	 * each motion's frames (compose()), made when it first plays: own,
	 * or for a model its shared race's
	 */
	s16 **frames;
	s16 *own[GEAR_MOTIONS];
	u32 weapon[4]; /* the bones whose scaled elements are kept */
	int armed;
	const struct race *battle; /* a player's battle motions, or NULL */
	int battle_read;
	float unrest[16]; /* bone 0's first idle frame, inverted */
	float scale;
	int used;
	u8 big_logged;
};

struct gchar {
	u32 id;
	int used, motion;
	int once; /* a motion played once over motion, plus 1; 0 for none */
	/*
	 * an extra motion asked for and not read yet, plus 1, which plays
	 * once if it is read by the frame wait_until
	 */
	int wanted;
	u32 wait_until;
	/*
	 * the motion asked for, which motion stands in for until it is read,
	 * and the frame a once played over it waits for it until
	 */
	int asked;
	u32 hold_until;
	/* the motion eased out of and its frame then; fade 1 to 0 */
	int from;
	float from_time, fade, fade_for;
	float rate; /* times the motion's own speed */
	struct kind *kind;
	float root[16];
	float time, depth;
	u8 seen, was, posed;
	float big; /* size_of() */
	C3D_FVec *rows;
	u32 tint; /* light added, 0xAABBGGRR as a constant colour; 0 none */
	u8 hidden; /* not drawn: ours, seen from our own eyes */
	/* its motion plays once and stays on its last frame (gear_hold_end) */
	u8 to_end;
	float size; /* times its kind's scale; 0 as it is */
	u8 stood_in; /* drawn as another kind while its own has no room */
	/*
	 * the face's motion, mouth or blink, over the body's: its number
	 * plus 1, 0 for none; its frame; how many mouth cycles are left, and
	 * how many seconds until the next blink
	 */
	int face, mouth;
	float face_time, blink;
	u32 face_wait;
};

/*
 * A model's race file, which only the CPU reads. Models with the same
 * one share it and the frames composed from it: 2820 models have 976
 * race files, and a monster's composed motions take up to half a
 * megabyte.
 */
struct shared_race {
	u8 *blob;
	u32 bytes, refs;
	struct race race;
	s16 *frames[GEAR_MOTIONS];
	struct shared_race *next;
};

struct model {
	u32 number;
	u8 *blob; /* its piece, in linear memory for the GPU */
	struct shared_race *sr;
	struct piece piece;
	struct model *next;
};

static FILE *g_pak, *g_mpak;
static u32 *g_index, g_npieces, *g_mindex, g_nmodels, *g_uindex, g_nmounts;
/*
 * A mount is a model of mounts.pak (tools/mounts3ds.py), numbered from
 * MOUNT_MODEL apart from model.pak's. Its rider's motions and place on
 * it are in mounts.bin, for each race.
 */
#define MOUNT_MODEL 0x10000u
#define MOUNTS 64
struct seat {
	u8 set, seat_bone, sit_bone, pad;
	float off[3], turn, size, seat[3], sit[3];
};
static struct seat g_seat[MOUNTS][RACES];
static u32 g_seats;
static struct model *g_models;
static struct shared_race *g_shared;
static u16 *g_family; /* families.bin, read whole: its head, then each's */
static u32 g_nfamily;
static u32 g_race_files[BODIES + 1];
static u32 g_gear[BODIES][SLOTS][GROUPS][2];
static struct race g_race[BODIES + 1];
/*
 * A player's battle motions (tools/gear3ds.py's BATTLE), by its main
 * hand's battle kind: each race's kinds a main hand model, and each race
 * and kind's file, read when first played
 */
static u8 *g_bkinds[BODIES + 1];
static size_t g_nbkinds[BODIES + 1];
/* each race's ranged kinds, a ranged model each (battle/<race>.xl) */
static u8 *g_rkinds[BODIES + 1];
static size_t g_nrkinds[BODIES + 1];
static struct race *g_battle[BODIES + 1][256];
static struct piece *g_pieces;
static struct kind g_kind[KINDS];
static struct gchar g_char[CHARS];
static DVLB_s *g_dvlb;
static shaderProgram_s g_prog;
static int g_u_proj, g_u_view, g_u_bones, g_u_light, g_u_colour, g_open;
static u32 g_tick;
static u32 g_posed; /* how many gear_pose() posed */
static float g_reach = 1.0f, g_far = 80.0f; /* gear_reach() */
static float g_detail = 1.0f; /* g_reach, longer in a narrow view */
static u32 g_self; /* gear_self() */

static u32 heap_free(void);

/* the shared textures, by the hash of their texels */
static struct {
	u32 hash;
	C3D_Tex *tex;
} g_tex[1024];
static u32 g_ntex;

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
	if (size)
		*size = n;
	return p;
}

static u32 track_bytes(const u8 *t, u32 frames)
{
	u32 flags;

	memcpy(&flags, t, 4);
	return 4 + 8 * (flags & EACH_ROTATION ? frames : 1) +
	       12 * (flags & EACH_OFFSET ? frames : 1) +
	       (flags & SCALE_ONE ? 0 : 12 * (flags & EACH_SCALE ? frames : 1));
}

/* frame f of a track as 10 floats: the rotation, the offset, the scale */
static void track_frame(const u8 *t, u32 f, u32 frames, float *out)
{
	const s16 *q;
	u32 flags;
	float len = 0.0f;

	memcpy(&flags, t, 4);
	t += 4;
	q = (const s16 *)t + 4 * (flags & EACH_ROTATION ? f : 0);
	for (int i = 0; i < 4; ++i) {
		out[i] = q[i] * (1.0f / 32767.0f);
		len += out[i] * out[i];
	}
	len = len > 0.0f ? 1.0f / sqrtf(len) : 1.0f;
	for (int i = 0; i < 4; ++i)
		out[i] *= len;
	t += 8 * (flags & EACH_ROTATION ? frames : 1);
	memcpy(out + 4, t + 12 * (flags & EACH_OFFSET ? f : 0), 12);
	t += 12 * (flags & EACH_OFFSET ? frames : 1);
	if (flags & SCALE_ONE)
		out[7] = out[8] = out[9] = 1.0f;
	else
		memcpy(out + 7, t + 12 * (flags & EACH_SCALE ? f : 0), 12);
}

/* a race file's skeleton and motions, from just past its RACE_MAGIC */
/* a motion of a race file at p, as tools/gear3ds.py lays it; past its end */
static const u8 *parse_motion(struct motion *mo, u32 nbones, const u8 *p)
{
	memcpy(&mo->frames, p, 4);
	memcpy(&mo->speed, p + 4, 4);
	p += 8;
	for (int l = 0; l < LAYERS; ++l) {
		struct layer *y = &mo->layer[l];

		y->moves = 0;
		memcpy(&y->frames, p, 4);
		y->kinds = p + 4;
		p += 4 + ((nbones + 3) & ~3u);
		y->bone = calloc(nbones, sizeof(*y->bone));
		for (u32 b = 0; b < nbones; ++b)
			if (y->kinds[b]) {
				y->moves = 1;
				y->bone[b] = p;
				p += track_bytes(p, y->frames);
			}
	}
	return p;
}

static int parse_race(struct race *r, const u8 *p)
{
	memcpy(&r->nbones, p, 4);
	if (r->nbones > MAX_BONES)
		return 0;
	r->parents = (const u32 *)(p + 12);
	r->rest = (const float *)(p + 12 + 4 * r->nbones);
	memcpy(&r->nmotions, p + 4, 4);
	if (r->nmotions > GEAR_MOTIONS)
		r->nmotions = GEAR_MOTIONS;
	p += 12 + 4 * r->nbones + 40 * r->nbones;
	for (u32 m = 0; m < r->nmotions; ++m)
		p = parse_motion(&r->motion[m], r->nbones, p);
	return 1;
}

/*
 * A battle file is read by a thread of its own, as the card may be busy
 * with others' reads for a second or more; the main thread parses it
 * once read. Until then its kind fights in its other motions
 * (playable()). A file's state: BATTLE_NONE, then asked, read (its bytes
 * in g_battle_file), then made. A read that fails, often for want of the
 * heap while the offline server is busy, is asked again BATTLE_WAIT_MS
 * later, BATTLE_TRIES times.
 */
enum { BATTLE_NONE, BATTLE_ASKED, BATTLE_READ, BATTLE_MADE };
#define BATTLE_TRIES 30
#define BATTLE_WAIT_MS 2000
static u32 g_battle_state[BODIES + 1][256]; /* __atomic */
static u8 *g_battle_file[BODIES + 1][256];
static size_t g_battle_size[BODIES + 1][256];
static u8 g_battle_tries[BODIES + 1][256];
static u32 g_battle_wait[BODIES + 1][256]; /* osGetTime()'s low bits */
static LightEvent g_battle_event;
static Thread g_battle_reader;
static int g_battle_quit; /* __atomic */

/*
 * What the main thread asks the reader for (ask()): a piece of gear.pak,
 * a model of model.pak, or from a race's extra file its index (at 0) or
 * a motion, each into the heap. The main thread copies what the GPU
 * draws into linear memory itself, as it makes the textures. A read's
 * state goes from asked to read to done, and the main thread frees it
 * when it takes what was read (taken()).
 */
enum { READ_FREE, READ_ASKED, READ_READING, READ_DONE };
enum {
	FROM_PIECES,
	FROM_MODELS,
	FROM_MOUNTS,
	FROM_EXTRA,
	FROM_ACTION,
	FROM_PAK_ACTION
};
#define READS 48
/*
 * A piece's or a model's entry is read into linear memory, where most of
 * it is copied, so the heap need not hold it whole: its blob is
 * linearAlloc()ed by ask(), on the main thread, and LINEAR_READS at most
 * are under way at once
 */
#define LINEAR_READS 2
struct read {
	u32 state; /* __atomic */
	int from, race;
	u32 number, at, bytes;
	u8 *blob;
	int ok;
};
static struct read g_reads[READS];
/*
 * The extra files, which only the reader opens: each race's extra
 * motions (race/<r>.xe) and the actions events play (race/<r>.xv,
 * tools/eventmotions3ds.py), set 0 and set 1. The mounts and the events'
 * own actions come after them, one file each.
 */
#define SETS 2
#define SET_MOUNTS 2
#define SET_PAK 3
/*
 * The last two kept open. The 3DS refuses an open past a few dozen files,
 * and a town's races would hold one each.
 */
#define EXTRA_OPEN 2
static struct {
	FILE *f;
	int set, race;
} g_extra_open[EXTRA_OPEN];
static int g_extra_next;
static const char *const g_set_tail[SETS] = { "xe", "xv" };
static const char g_set_magic[SETS][9] = { "XR3E0001", "XR3V0001" };
/* bytes an index entry, and the most entries */
static const u32 g_set_entry[SETS] = { 12, 16 };
static const u32 g_set_most[SETS] = { 256, 4096 };

static FILE *extra_file(int set, int race)
{
	char path[160];
	int i;

	for (i = 0; i < EXTRA_OPEN; i++)
		if (g_extra_open[i].f && g_extra_open[i].set == set &&
		    g_extra_open[i].race == race)
			return g_extra_open[i].f;
	i = g_extra_next;
	g_extra_next = (i + 1) % EXTRA_OPEN;
	if (g_extra_open[i].f)
		fclose(g_extra_open[i].f);
	if (set == SET_MOUNTS)
		data_path(path, sizeof(path), "mounts.pak");
	else if (set == SET_PAK)
		data_path(path, sizeof(path), "evactions.pak");
	else
		data_path(path, sizeof(path), "race/%d.%s", race,
			  g_set_tail[set]);
	g_extra_open[i].f = io_fopen(path, "rb");
	g_extra_open[i].set = set;
	g_extra_open[i].race = race;
	return g_extra_open[i].f;
}

/* an extra file's index: its magic, count and entries, in the heap */
static int read_extra_index(struct read *r)
{
	int set = r->from == FROM_ACTION;
	FILE *f = extra_file(set, r->race);
	u8 head[12];
	u32 n;

	if (!f || fseek(f, 0, SEEK_SET) || fread(head, 1, 12, f) != 12 ||
	    memcmp(head, g_set_magic[set], 8))
		return 0;
	memcpy(&n, head + 8, 4);
	if (n > g_set_most[set])
		return 0;
	r->bytes = 12 + g_set_entry[set] * n;
	r->blob = malloc(r->bytes);
	if (!r->blob)
		return 0;
	memcpy(r->blob, head, 12);
	return fread(r->blob + 12, g_set_entry[set], n, f) == n;
}

/* 1 when from's entries are read into linear memory */
static int in_linear(int from)
{
	return from == FROM_PIECES || from == FROM_MODELS ||
	       from == FROM_MOUNTS;
}

/* a read's blob freed, from where it was taken */
static void free_blob(int from, u8 *blob)
{
	if (blob && in_linear(from))
		linearFree(blob);
	else
		free(blob);
}

static void do_read(struct read *r)
{
	FILE *f = r->from == FROM_PIECES ? g_pak :
		  r->from == FROM_MODELS ? g_mpak :
		  r->from == FROM_MOUNTS ? extra_file(SET_MOUNTS, 0) :
		  r->from == FROM_PAK_ACTION ?
					   extra_file(SET_PAK, 0) :
					   extra_file(r->from == FROM_ACTION,
						      r->race);

	if ((r->from == FROM_EXTRA || r->from == FROM_ACTION) && !r->at) {
		r->ok = read_extra_index(r);
		return;
	}
	if (!in_linear(r->from))
		r->blob = malloc(r->bytes);
	r->ok = f && r->blob && !fseek(f, r->at, SEEK_SET) &&
		fread(r->blob, 1, r->bytes, f) == r->bytes;
	if (!r->ok)
		log_line("read %d %lu (%lu KB): %s, %lu KB heap free\n",
			 r->from, (unsigned long)r->number,
			 (unsigned long)(r->bytes >> 10),
			 !f	  ? "no file" :
			 !r->blob ? "no memory" :
				    "not read",
			 (unsigned long)(heap_free() >> 10));
}

static void do_reads(void)
{
	for (int i = 0; i < READS; ++i) {
		struct read *r = &g_reads[i];
		u32 asked = READ_ASKED;

		if (!__atomic_compare_exchange_n(
			    &r->state, &asked, READ_READING, false,
			    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
			continue;
		io_lock_after();
		do_read(r);
		io_unlock();
		__atomic_store_n(&r->state, READ_DONE, __ATOMIC_RELEASE);
	}
}

/*
 * The read of from's number, asked for the first time it is called:
 * NULL when no read is free. Without the reader the read is done at
 * once.
 */
static struct read *ask(int from, int race, u32 number, u32 at, u32 bytes)
{
	struct read *free_read = NULL;
	int linear = 0;

	for (int i = 0; i < READS; ++i) {
		struct read *r = &g_reads[i];
		u32 state = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);

		if (state == READ_FREE) {
			if (!free_read)
				free_read = r;
			continue;
		}
		if (r->from == from && r->race == race && r->number == number)
			return r;
		linear += in_linear(r->from);
	}
	if (!free_read || (in_linear(from) && linear >= LINEAR_READS))
		return NULL;
	memset(free_read, 0, sizeof(*free_read));
	if (in_linear(from)) {
		free_read->blob = linearAlloc(bytes);
		if (!free_read->blob)
			return NULL;
	}
	free_read->from = from;
	free_read->race = race;
	free_read->number = number;
	free_read->at = at;
	free_read->bytes = bytes;
	if (!g_battle_reader) {
		do_read(free_read);
		free_read->state = READ_DONE;
		return free_read;
	}
	__atomic_store_n(&free_read->state, READ_ASKED, __ATOMIC_RELEASE);
	LightEvent_Signal(&g_battle_event);
	return free_read;
}

static int read_done(const struct read *r)
{
	return __atomic_load_n(&r->state, __ATOMIC_ACQUIRE) == READ_DONE;
}

/* a done read's blob, which the caller keeps if it was read, else NULL */
static u8 *taken(struct read *r)
{
	u8 *blob = r->blob;

	if (!r->ok) {
		free_blob(r->from, blob);
		blob = NULL;
	}
	r->blob = NULL;
	__atomic_store_n(&r->state, READ_FREE, __ATOMIC_RELEASE);
	return blob;
}

/* every read dropped, once those under way are done: at a zone change */
static void drop_reads(void)
{
	for (int i = 0; i < READS; ++i) {
		struct read *r = &g_reads[i];
		u32 asked = READ_ASKED;

		if (__atomic_compare_exchange_n(&r->state, &asked, READ_DONE,
						false, __ATOMIC_ACQ_REL,
						__ATOMIC_ACQUIRE))
			r->ok = 0;
		while (__atomic_load_n(&r->state, __ATOMIC_ACQUIRE) ==
		       READ_READING)
			svcSleepThread(1000000);
		if (read_done(r)) {
			r->ok = 0;
			taken(r);
		}
	}
}

/*
 * The piece whose normals the reader works out, as a large one takes
 * longer than a frame can spare. The piece stays until they are done
 * (still_drawn(), drop_normals()).
 */
enum { JOB_NONE, JOB_ASKED, JOB_DONE, JOB_FAILED };
static struct {
	u32 state; /* __atomic */
	struct piece *piece;
	struct normal_group *group;
	struct normal_run *run;
	float *rest;
	u32 ngroups, nwhole, nruns, nbones;
} g_job;

static void do_normals(void)
{
	s32 prio = 0x30;
	int ok;

	if (__atomic_load_n(&g_job.state, __ATOMIC_ACQUIRE) != JOB_ASKED)
		return;
	/* below the main thread, which has the same core on an old 3DS */
	svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
	svcSetThreadPriority(CUR_THREAD_HANDLE, prio + 2);
	ok = piece_normals(g_job.group, g_job.ngroups, g_job.nwhole, g_job.run,
			   g_job.nruns, g_job.rest, g_job.nbones);
	for (u32 i = 0; ok && i < g_job.ngroups; ++i)
		GSPGPU_FlushDataCache(g_job.group[i].verts,
				      g_job.group[i].nverts * VERTEX);
	svcSetThreadPriority(CUR_THREAD_HANDLE, prio);
	__atomic_store_n(&g_job.state, ok ? JOB_DONE : JOB_FAILED,
			 __ATOMIC_RELEASE);
}

/* a finished job's memory given back: 0 while it is under way */
static int end_normals(void)
{
	u32 state = __atomic_load_n(&g_job.state, __ATOMIC_ACQUIRE);

	if (state == JOB_ASKED)
		return 0;
	if (state == JOB_NONE)
		return 1;
	g_job.piece->normals = state == JOB_DONE ? NORMALS_DONE :
						   g_tick + NORMALS_RETRY;
	free(g_job.group);
	free(g_job.run);
	free(g_job.rest);
	memset(&g_job, 0, sizeof(g_job));
	return 1;
}

/* no job left: before the pieces are freed */
static void drop_normals(void)
{
	while (!end_normals())
		svcSleepThread(1000000);
}

static void battle_reader(void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&g_battle_quit, __ATOMIC_ACQUIRE)) {
		LightEvent_Wait(&g_battle_event);
		do_reads();
		do_normals();
		for (int race = 1; race <= BODIES; ++race)
			for (int kind = 0; kind < 256; ++kind) {
				char path[160];

				if (__atomic_load_n(&g_battle_state[race][kind],
						    __ATOMIC_ACQUIRE) !=
				    BATTLE_ASKED)
					continue;
				data_path(path, sizeof(path), "battle/%d/%d.xr",
					  race, kind);
				io_lock_after();
				g_battle_file[race][kind] = read_all(
					path, &g_battle_size[race][kind], 0);
				io_unlock();
				__atomic_store_n(&g_battle_state[race][kind],
						 BATTLE_READ, __ATOMIC_RELEASE);
			}
	}
}

/* race's battle motions of kind: NULL while they are read, or if none */
static const struct race *load_battle(int race, int kind)
{
	struct race *b;
	u32 state =
		__atomic_load_n(&g_battle_state[race][kind], __ATOMIC_ACQUIRE);

	if (state == BATTLE_MADE)
		return g_battle[race][kind] && g_battle[race][kind]->blob ?
			       g_battle[race][kind] :
			       NULL;
	if (state == BATTLE_NONE && g_battle_tries[race][kind] &&
	    (s32)((u32)osGetTime() - g_battle_wait[race][kind]) < 0)
		return NULL;
	if (state == BATTLE_NONE && g_battle_reader) {
		__atomic_store_n(&g_battle_state[race][kind], BATTLE_ASKED,
				 __ATOMIC_RELEASE);
		LightEvent_Signal(&g_battle_event);
		return NULL;
	}
	if (state == BATTLE_ASKED)
		return NULL;
	if (state == BATTLE_NONE) {
		char path[160];

		data_path(path, sizeof(path), "battle/%d/%d.xr", race, kind);
		g_battle_file[race][kind] =
			read_all(path, &g_battle_size[race][kind], 0);
	}
	if (!g_battle_file[race][kind] &&
	    g_battle_tries[race][kind] < BATTLE_TRIES) {
		++g_battle_tries[race][kind];
		g_battle_wait[race][kind] = (u32)osGetTime() + BATTLE_WAIT_MS;
		log_line("battle %d/%d: not read (try %d), %lu KB heap free\n",
			 race, kind, g_battle_tries[race][kind],
			 (unsigned long)(heap_free() >> 10));
		__atomic_store_n(&g_battle_state[race][kind], BATTLE_NONE,
				 __ATOMIC_RELEASE);
		return NULL;
	}
	g_battle_state[race][kind] = BATTLE_MADE;
	b = g_battle[race][kind] = calloc(1, sizeof(*b));
	if (!b) {
		free(g_battle_file[race][kind]);
		g_battle_file[race][kind] = NULL;
		return NULL;
	}
	b->blob = g_battle_file[race][kind];
	g_battle_file[race][kind] = NULL;
	if (!b->blob || g_battle_size[race][kind] < 20 ||
	    memcmp(b->blob, RACE_MAGIC, 8) || !parse_race(b, b->blob + 8)) {
		free(b->blob);
		b->blob = NULL;
		return NULL;
	}
	return b;
}

int gear_body(int race)
{
	if (race >= 1 && race <= RACES)
		return race;
	if (race >= FIRST_CHILD && race < FIRST_CHILD + BODIES - RACES &&
	    g_race_files[race - FIRST_CHILD + RACES + 1])
		return race - FIRST_CHILD + RACES + 1;
	return 0;
}

int gear_battle_kind(int race, const u16 look[9])
{
	u32 model = look[6] & 0xfff;

	if (race < 1 || race > BODIES || model >= g_nbkinds[race])
		return -1;
	return g_bkinds[race][model];
}

int gear_ranged_kind(int race, const u16 look[9])
{
	u32 model = look[8] & 0xfff;

	if (race < 1 || race > BODIES || model >= g_nrkinds[race] ||
	    g_rkinds[race][model] == 0xff)
		return -1;
	return g_rkinds[race][model];
}

/* a player kind's battle motions, by its main hand: those of no kind */
static const struct race *battle_of(struct kind *k)
{
	u32 model = k->look[6] & 0xfff;

	if (!k->battle_read && k->race >= 1 && k->race <= BODIES) {
		int kind = model < g_nbkinds[k->race] ?
				   g_bkinds[k->race][model] :
				   -1;

		k->battle = kind >= 0 ? load_battle(k->race, kind) : NULL;
		/* asked for and not read yet: asked again next time */
		k->battle_read = kind < 0 ||
				 __atomic_load_n(&g_battle_state[k->race][kind],
						 __ATOMIC_ACQUIRE) ==
					 BATTLE_MADE;
		if (k->battle_read)
			log_line("battle: race %d main model %u kind %d, %s\n",
				 k->race, model, kind,
				 k->battle ? "motions read" : "no motions");
	}
	return k->battle;
}

static int load_race(int race)
{
	struct race *r = &g_race[race];
	char path[160];
	size_t size = 0;

	if (r->blob)
		return 1;
	data_path(path, sizeof(path), "race/%d.xr", race);
	r->blob = read_all(path, &size, 0);
	if (!r->blob || size < 20 || memcmp(r->blob, RACE_MAGIC, 8)) {
		free(r->blob);
		r->blob = NULL;
		return 0;
	}
	data_path(path, sizeof(path), "battle/%d.xk", race);
	g_bkinds[race] = read_all(path, &g_nbkinds[race], 0);
	data_path(path, sizeof(path), "battle/%d.xl", race);
	g_rkinds[race] = read_all(path, &g_nrkinds[race], 0);
	return parse_race(r, r->blob + 8);
}

/* a texture's place in g_tex, plus one; 0 when it could not be made */
static u16 texture(const struct gear_tex *t, const u8 *data)
{
	GPU_TEXCOLOR fmt = t->format ? GPU_RGBA4 : GPU_RGB565;
	C3D_Tex *tex;
	u32 room;
	bool ok;

	u32 at = g_ntex;

	for (u32 i = 0; i < g_ntex; ++i) {
		if (g_tex[i].tex && g_tex[i].hash == t->hash)
			return (u16)(i + 1);
		if (!g_tex[i].tex && at == g_ntex)
			at = i;
	}
	if (at == ARRAY_SIZE(g_tex))
		return 0;
	tex = calloc(1, sizeof(*tex));
	ok = t->levels > 1 ? C3D_TexInitMipmap(tex, t->width, t->height, fmt) :
			     C3D_TexInit(tex, t->width, t->height, fmt);
	if (!ok) {
		free(tex);
		return 0;
	}
	room = C3D_TexCalcTotalSize(tex->size, tex->maxLevel);
	memcpy(tex->data, data + t->offset, t->bytes < room ? t->bytes : room);
	C3D_TexFlush(tex);
	C3D_TexSetFilter(tex, GPU_LINEAR, GPU_LINEAR);
	if (t->levels > 1)
		C3D_TexSetFilterMipmap(tex, GPU_LINEAR);
	C3D_TexSetWrap(tex, GPU_REPEAT, GPU_REPEAT);
	g_tex[at].hash = t->hash;
	g_tex[at].tex = tex;
	if (at == g_ntex)
		++g_ntex;
	return (u16)(at + 1);
}

/* a piece's parts, from its "XG3P0001" */
static int parse_piece(struct piece *p, const u8 *blob)
{
	const struct gear_tex *tt;
	u32 tex_start, geo;

	if (memcmp(blob, "XG3P0001", 8))
		return 0;
	memcpy(&p->hides, blob + 8, 4);
	memcpy(p->bones, blob + 12, 16);
	memcpy(&p->ntex, blob + 28, 4);
	memcpy(p->count, blob + 32, 12);
	memcpy(&tex_start, blob + 44, 4);
	memcpy(&geo, blob + 48, 4);
	p->geo = blob + geo;
	tt = (const struct gear_tex *)(blob + 56);
	p->batch = (const struct gear_batch *)(tt + p->ntex);
	for (u32 i = 0; i < p->ntex && i < PIECE_TEXTURES; ++i)
		p->tex[i] = texture(&tt[i], blob + tex_start);
	return 1;
}

/* a pak's entry for number (its index: number, where, bytes), or NULL */
/*
 * The extra motions are numbered from GEAR_MOTIONS by their names'
 * places in g_extra_name: gear.h's first, then those gear_named() adds.
 */
#define EXTRA_NAMES 256
static char g_extra_name[EXTRA_NAMES][4] = {
	"fh1", "fhb", "fhc", "fhd", "fh3", "fh5",
	"fh6", "fh7", "fh9", "fh4", "fha", "rx2",
};
static int g_extra_names = GEAR_NAMED - GEAR_MOTIONS;
/*
 * each name's action value plus 1 (gear_action), with its 4 letters; 0
 * for an extra motion's 3
 */
static u32 g_extra_value[EXTRA_NAMES];
/* the most bytes of extra motions kept: the one posed longest ago goes */
#define EXTRA_BYTES (1u << 20)
/* frames a character waits for an extra motion to be read */
#define WANT_FRAMES 45
/* how long a once's last frame waits for the extra motion after it */
#define HOLD_FRAMES 90

struct extra {
	u32 value; /* an action's value (set 1) */
	char name[4];
	u32 at, bytes;
	u8 *blob; /* NULL until read */
	struct motion mo;
	u32 posed; /* the frame it was last asked for in */
};

/* a race's extra file: its index once read */
struct extras {
	int state;
	u32 n;
	struct extra *e;
	/* each name's entry, plus 1: 0 when it has none, -1 not looked for */
	s16 of[EXTRA_NAMES];
};
enum { EXTRA_UNREAD, EXTRA_READ, EXTRA_NONE };
static struct extras g_extras[SETS][BODIES + 1];
static u32 g_extra_bytes;

/*
 * The actions 0x5B plays, and any on a model (evactions.pak,
 * tools/eventactions3ds.py): its index, an entry a key (a body, or
 * PAK_MODEL + a model), value, name, where and bytes, sorted so; and
 * those read, the one posed longest ago let go for another
 */
#define PAK_MODEL 0x10000000u
#define PAK_ENTRY 20
#define PAK_ACTIONS 24
#define MODEL_ACTION 0x80000000u /* event.h's EV_MODEL_ACTION */
static u8 *g_aindex;
static u32 g_nactions;
static struct pak_action {
	u32 key;
	int m; /* its number, as gear_action() gave it */
	u8 *blob; /* NULL while it is read */
	struct motion mo;
	u32 posed;
} g_pak_action[PAK_ACTIONS];

int gear_named(const char *name)
{
	for (int i = 0; i < g_extra_names; ++i)
		if (!g_extra_value[i] && !strncmp(g_extra_name[i], name, 3))
			return GEAR_MOTIONS + i;
	if (g_extra_names == EXTRA_NAMES)
		return -1;
	snprintf(g_extra_name[g_extra_names], 4, "%.3s", name);
	return GEAR_MOTIONS + g_extra_names++;
}

int gear_has_action(u32 value, const char name[4])
{
	value &= ~MODEL_ACTION;
	for (u32 i = 0; g_aindex && i < g_nactions; ++i) {
		const u8 *e = g_aindex + PAK_ENTRY * i;

		if (!memcmp(e + 4, &value, 4) && !memcmp(e + 8, name, 4))
			return 1;
	}
	return 0;
}

int gear_action(u32 value, const char name[4])
{
	for (int i = 0; i < g_extra_names; ++i)
		if (g_extra_value[i] == value + 1 &&
		    !memcmp(g_extra_name[i], name, 4))
			return GEAR_MOTIONS + i;
	if (g_extra_names == EXTRA_NAMES)
		return -1;
	memcpy(g_extra_name[g_extra_names], name, 4);
	g_extra_value[g_extra_names] = value + 1;
	return GEAR_MOTIONS + g_extra_names++;
}

/* the extra motion or action number of an entry of set's index */
static int extra_number(int set, const struct extra *e)
{
	return set ? gear_action(e->value, e->name) : gear_named(e->name);
}

/*
 * 1 once race's index of set is read: 0 while it is, or if it has
 * none
 */
static int extra_index(int set, int race)
{
	struct extras *x = &g_extras[set][race];
	u32 size = g_set_entry[set];
	struct read *r;
	u8 *blob;

	if (x->state != EXTRA_UNREAD)
		return x->state == EXTRA_READ;
	r = ask(set ? FROM_ACTION : FROM_EXTRA, race, 0, 0, 0);
	if (!r || !read_done(r))
		return 0;
	blob = taken(r);
	if (blob)
		memcpy(&x->n, blob + 8, 4);
	x->e = blob ? calloc(x->n, sizeof(*x->e)) : NULL;
	if (!x->e) {
		free(blob);
		x->state = EXTRA_NONE;
		return 0;
	}
	for (u32 i = 0; i < x->n; ++i) {
		const u8 *at = blob + 12 + size * i;

		if (set) {
			memcpy(&x->e[i].value, at, 4);
			at += 4;
		}
		memcpy(x->e[i].name, at, set ? 4 : 3);
		memcpy(&x->e[i].at, at + 4, 4);
		memcpy(&x->e[i].bytes, at + 8, 4);
	}
	for (int k = 0; k < EXTRA_NAMES; ++k)
		x->of[k] = -1;
	free(blob);
	x->state = EXTRA_READ;
	return 1;
}

/* whether a character of race plays m, or eases out of it */
static int extra_in_use(int race, int m)
{
	for (int i = 0; i < CHARS; ++i) {
		const struct gchar *c = &g_char[i];

		if (c->used && c->kind && c->kind->race == race &&
		    (c->motion == m || c->once == m + 1 ||
		     (c->fade > 0.0f && c->from == m)))
			return 1;
	}
	return 0;
}

static void free_extra(struct extra *e)
{
	for (int l = 0; l < LAYERS; ++l) {
		free(e->mo.layer[l].bone);
		e->mo.layer[l].bone = NULL;
	}
	free(e->blob);
	e->blob = NULL;
	g_extra_bytes -= e->bytes;
}

/* room for bytes more of extra motions, made by letting the oldest go */
static void extra_room(u32 bytes)
{
	while (g_extra_bytes + bytes > EXTRA_BYTES) {
		struct extra *oldest = NULL;

		for (int set = 0; set < SETS; ++set)
			for (int race = 1; race <= BODIES; ++race)
				for (u32 i = 0; i < g_extras[set][race].n;
				     ++i) {
					struct extra *e =
						&g_extras[set][race].e[i];

					if (e->blob &&
					    (!oldest ||
					     e->posed < oldest->posed) &&
					    !extra_in_use(race,
							  extra_number(set, e)))
						oldest = e;
				}
		if (!oldest)
			return;
		free_extra(oldest);
	}
}

/*
 * A race's extra motion m, asked for the first time: NULL while it is
 * read, or when the race has none
 */
static const struct motion *extra_motion(int race, int m)
{
	int k = m - GEAR_MOTIONS;
	int set = k >= 0 && k < EXTRA_NAMES && g_extra_value[k];
	struct extras *x = &g_extras[set][race];
	struct extra *e;
	struct read *r;
	u8 *blob;

	if (k < 0 || k >= g_extra_names || !g_race[race].blob ||
	    !extra_index(set, race))
		return NULL;
	if (x->of[k] < 0) {
		x->of[k] = 0;
		for (u32 i = 0; i < x->n; ++i)
			if (set ? x->e[i].value + 1 == g_extra_value[k] &&
					    !memcmp(x->e[i].name,
						    g_extra_name[k], 4) :
				  !strncmp(x->e[i].name, g_extra_name[k], 3))
				x->of[k] = (s16)(i + 1);
	}
	if (!x->of[k])
		return NULL;
	e = &x->e[x->of[k] - 1];
	e->posed = g_tick;
	if (e->blob)
		return &e->mo;
	r = ask(set ? FROM_ACTION : FROM_EXTRA, race, (u32)x->of[k], e->at,
		e->bytes);
	if (!r || !read_done(r))
		return NULL;
	blob = taken(r);
	if (!blob) {
		x->of[k] = 0;
		return NULL;
	}
	extra_room(e->bytes);
	e->blob = blob;
	parse_motion(&e->mo, g_race[race].nbones, blob);
	g_extra_bytes += e->bytes;
	return &e->mo;
}

static const u32 *find(const u32 *index, u32 n, u32 number)
{
	u32 lo = 0, hi = n;

	while (lo < hi) {
		u32 mid = (lo + hi) / 2;

		if (index[3 * mid] < number)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo < n && index[3 * lo] == number ? index + 3 * lo : NULL;
}

/*
 * How far the whole version's vertices are from the bone they hang on
 * most. A vertex's first bone part is its offset times its weight, with
 * the weight last. A body's parts are each near a bone, but a tree or a
 * statue is a few bones with everything hung on them.
 */
static float piece_size(const struct piece *p)
{
	const struct gear_batch *b = p->batch, *leader = b;
	float most = 0.0f;

	for (u32 i = 0; i < p->count[0]; ++i, ++b) {
		const u16 *index = (const u16 *)(p->geo + b->ioff);

		if (!(b->flags & SAME_GROUP))
			leader = b;
		for (u32 k = 0; k < b->indices; ++k) {
			const float *v = (const float *)(p->geo + leader->voff +
							 index[k] * VERTEX);
			float d;

			if (v[3] < 0.5f)
				continue;
			d = (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) /
			    (v[3] * v[3]);
			most = fmaxf(most, d);
		}
	}
	return sqrtf(most);
}

/*
 * A piece's n bytes, read into the heap, parsed into p. Its texels are
 * copied into textures of their own, so linear memory keeps only its
 * head and its geometry, the geometry where the texels began. The blob
 * kept, or NULL. The caller frees blob.
 */
static u8 *split_piece(const u8 *blob, u32 n, struct piece *p)
{
	u32 tex_start, geo, geo_bytes;
	u8 *keep;

	if (n < 56)
		return NULL;
	memcpy(&tex_start, blob + 44, 4);
	memcpy(&geo, blob + 48, 4);
	memcpy(&geo_bytes, blob + 52, 4);
	if (tex_start > geo || geo > n || geo_bytes > n - geo ||
	    !parse_piece(p, blob))
		return NULL;
	keep = linearAlloc(tex_start + geo_bytes);
	if (!keep)
		return NULL;
	memcpy(keep, blob, tex_start);
	memcpy(keep + tex_start, blob + geo, geo_bytes);
	p->geo = keep + tex_start;
	p->batch = (const struct gear_batch *)(keep +
					       ((const u8 *)p->batch - blob));
	p->size = piece_size(p);
	return keep;
}

/* the frames' lists a race file's layers were given (parse_race) */
static void free_layers(struct race *r)
{
	for (u32 m = 0; m < r->nmotions; ++m)
		for (int l = 0; l < LAYERS; ++l) {
			free(r->motion[m].layer[l].bone);
			r->motion[m].layer[l].bone = NULL;
		}
}

/* load_piece's and load_model's answer while the card is read */
static struct piece g_wait_piece;
static struct model g_wait_model;
/*
 * A piece just read is kept this many frames for the rest of its kind,
 * which may be read later, though no kind uses it yet
 */
#define READ_GRACE 300

/* a gear file's piece, read the first time it is needed */
static struct piece *load_piece(u32 number)
{
	const u32 *e;
	struct read *r;
	struct piece *p;
	u8 *entry, *blob;

	for (p = g_pieces; p; p = p->next)
		if (p->number == number)
			return p;
	e = find(g_index, g_npieces, number);
	if (!e)
		return NULL;
	r = ask(FROM_PIECES, 0, number, e[1], e[2]);
	if (!r || !read_done(r))
		return &g_wait_piece;
	entry = taken(r);
	p = entry ? calloc(1, sizeof(*p)) : NULL;
	blob = p ? split_piece(entry, e[2], p) : NULL;
	free_blob(FROM_PIECES, entry);
	if (!blob) {
		free(p);
		return NULL;
	}
	p->blob = blob;
	p->number = number;
	p->drawn = g_tick + READ_GRACE;
	p->next = g_pieces;
	g_pieces = p;
	return p;
}

/* one model fewer sharing sr: freed with the last */
static void let_go_race(struct shared_race *sr)
{
	if (!sr || --sr->refs)
		return;
	for (struct shared_race **at = &g_shared; *at; at = &(*at)->next)
		if (*at == sr) {
			*at = sr->next;
			break;
		}
	for (int m = 0; m < GEAR_MOTIONS; ++m)
		free(sr->frames[m]);
	free_layers(&sr->race);
	free(sr->blob);
	free(sr);
}

/* the race file of n bytes at p, shared with any model that has it */
static struct shared_race *share_race(const u8 *p, u32 n)
{
	struct shared_race *sr;

	for (sr = g_shared; sr; sr = sr->next)
		if (sr->bytes == n && !memcmp(sr->blob, p, n)) {
			++sr->refs;
			return sr;
		}
	if (n < 20 || memcmp(p, RACE_MAGIC, 8))
		return NULL;
	sr = calloc(1, sizeof(*sr));
	if (!sr)
		return NULL;
	sr->blob = malloc(n);
	if (sr->blob)
		memcpy(sr->blob, p, n);
	if (!sr->blob || !parse_race(&sr->race, sr->blob + 8)) {
		free_layers(&sr->race);
		free(sr->blob);
		free(sr);
		return NULL;
	}
	sr->bytes = n;
	sr->refs = 1;
	sr->next = g_shared;
	g_shared = sr;
	return sr;
}

/*
 * A model's entry in model.pak: its head ("XM3M0001", where its piece and
 * race file are), its piece split into linear memory (split_piece) and
 * its race file shared (share_race). 1, or 0 with what was read left in m
 * to free.
 */
static int read_model(struct model *m, const u8 *entry, u32 bytes)
{
	u32 head[4];

	if (bytes < 8 + sizeof(head) || memcmp(entry, "XM3M0001", 8))
		return 0;
	memcpy(head, entry + 8, sizeof(head));
	if (head[0] + head[1] > bytes || head[2] + head[3] > bytes)
		return 0;
	m->blob = split_piece(entry + head[0], head[1], &m->piece);
	if (!m->blob)
		return 0;
	m->sr = share_race(entry + head[2], head[3]);
	return m->sr != NULL;
}

/* m and what only it holds freed */
static void free_model(struct model *m)
{
	if (m->blob)
		linearFree(m->blob);
	let_go_race(m->sr);
	free(m);
}

/* why a model has no kind, once a model, with the heap then */
static void kind_failed(int model, const char *why, u32 bytes)
{
	static int said[32];
	static u32 n;

	for (u32 i = 0; i < n && i < ARRAY_SIZE(said); ++i)
		if (said[i] == model)
			return;
	said[n++ % ARRAY_SIZE(said)] = model;
	log_line("model %d: no kind, %s (%lu KB), %lu KB heap free, ", model,
		 why, (unsigned long)(bytes >> 10),
		 (unsigned long)(heap_free() >> 10));
	log_line("%lu KB at most in a block\n",
		 (unsigned long)(heap_largest() >> 10));
}

/*
 * A model that failed to be made waits MODEL_RETRY_MS before it is read
 * again, rather than being read every frame
 */
#define MODEL_RETRY_MS 2000
#define MODEL_FAILS 16
static struct {
	u32 number;
	u64 until;
} g_failed[MODEL_FAILS];
static u32 g_nfailed;

static void model_failed(u32 number)
{
	g_failed[g_nfailed % MODEL_FAILS].number = number;
	g_failed[g_nfailed % MODEL_FAILS].until = osGetTime() + MODEL_RETRY_MS;
	++g_nfailed;
}

static int model_failed_now(u32 number)
{
	u64 now = osGetTime();

	for (int i = 0; i < MODEL_FAILS; ++i)
		if (g_failed[i].number == number && g_failed[i].until > now)
			return 1;
	return 0;
}

/*
 * An NPC's or a monster's model (tools/model3ds.py), read the first time
 * it is needed: one piece, and a race file. The reader reads its entry
 * whole into linear memory, split_piece() keeps the piece there, and the
 * race file is copied to the heap.
 */
static struct model *load_model(u32 number)
{
	const u32 *e;
	struct read *r;
	struct model *m;
	u8 *entry;
	int ok;

	for (m = g_models; m; m = m->next)
		if (m->number == number)
			return m;
	if (number >= MOUNT_MODEL)
		e = g_nmounts ? find(g_uindex, g_nmounts,
				     number - MOUNT_MODEL) :
				NULL;
	else
		e = g_mpak ? find(g_mindex, g_nmodels, number) : NULL;
	if (!e) {
		kind_failed((int)number, "not in the pak", 0);
		return NULL;
	}
	r = ask(number >= MOUNT_MODEL ? FROM_MOUNTS : FROM_MODELS, 0, number,
		e[1], e[2]);
	if (!r || !read_done(r))
		return &g_wait_model;
	entry = taken(r);
	m = entry ? calloc(1, sizeof(*m)) : NULL;
	ok = m && read_model(m, entry, e[2]);
	free_blob(FROM_MODELS, entry);
	if (!m) {
		kind_failed((int)number, "its entry not read", e[2]);
		model_failed(number);
		return NULL;
	}
	if (!ok) {
		kind_failed((int)number, "not made from its entry", e[2]);
		model_failed(number);
		free_model(m);
		return NULL;
	}
	m->number = number;
	m->next = g_models;
	g_models = m;
	return m;
}

/* a race's model in a slot as a gear file (tools/xifiles.py) */
static u32 gear_file(int race, int slot, u32 model)
{
	for (int g = 0; g < GROUPS; ++g) {
		u32 first = g_gear[race - 1][slot][g][0];
		u32 count = g_gear[race - 1][slot][g][1];

		if (model < count)
			return first ? first + model : 0;
		model -= count;
	}
	return 0;
}

/* bone 0's first frame as a D3D row-major matrix, inverted (rigid) */
static void unrest_of(float *m, const float *f)
{
	float x = f[0], y = f[1], z = f[2], w = f[3], r[9];

	r[0] = 1 - 2 * (y * y + z * z);
	r[1] = 2 * (x * y + z * w);
	r[2] = 2 * (x * z - y * w);
	r[3] = 2 * (x * y - z * w);
	r[4] = 1 - 2 * (x * x + z * z);
	r[5] = 2 * (y * z + x * w);
	r[6] = 2 * (x * z + y * w);
	r[7] = 2 * (y * z - x * w);
	r[8] = 1 - 2 * (x * x + y * y);
	memset(m, 0, 16 * sizeof(float));
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			m[4 * i + j] = r[3 * j + i];
	for (int j = 0; j < 3; ++j)
		m[12 + j] = -(f[4] * m[j] + f[5] * m[4 + j] + f[6] * m[8 + j]);
	m[15] = 1.0f;
}

static void mat_mul(float *out, const float *a, const float *b)
{
	float r[16];

	for (int i = 0; i < 4; ++i)
		for (int j = 0; j < 4; ++j)
			r[4 * i + j] = a[4 * i] * b[j] +
				       a[4 * i + 1] * b[4 + j] +
				       a[4 * i + 2] * b[8 + j] +
				       a[4 * i + 3] * b[12 + j];
	memcpy(out, r, sizeof(r));
}

/*
 * The layer bone b of mo is taken from, NULL for its rest. An action has
 * one last layer for armed and unarmed, in the armed place: it moves what
 * a model holds, as Nanaa Mihgo's in Windurst's opening.
 */
static const struct layer *layer_of(const struct motion *mo,
				    const u32 weapon[4], int armed, u32 b)
{
	const int last = armed || !mo->layer[3].moves ? 2 : 3;
	const int order[3] = { 0, 1, last };
	const struct layer *from = NULL;

	for (int i = 0; i < 3; ++i) {
		const struct layer *y = &mo->layer[order[i]];
		int kind = y->kinds[b];

		if (kind == 1 ||
		    (kind == 2 && (weapon[b / 32] >> (b % 32)) & 1))
			from = y;
	}
	return from;
}

/*
 * A motion's frames for every bone, composed once, in 16 bits, half what
 * floats take: first each bone's two steps (floats), for its offset and
 * for its scale, as large as they need be; then each frame's bones, 10
 * numbers each: the rotation in steps of Q_STEP, the offset and the
 * scale in the bone's.
 */
#define Q_STEP (1.0f / 32767.0f)
#define STEPS(nb) (4 * (nb)) /* where the frames start, in s16s */

static s16 to_s16(float v, float step)
{
	return (s16)lrintf(fmaxf(-32767.0f, fminf(32767.0f, v / step)));
}

/* bone b at frame f of composed frames, as 10 floats in out */
static const float *unpack(const s16 *frames, u32 nb, u32 f, u32 b, float *out)
{
	const float *step = (const float *)frames + 2 * b;
	const s16 *v = frames + STEPS(nb) + 10 * (f * nb + b);

	for (int i = 0; i < 4; ++i)
		out[i] = v[i] * Q_STEP;
	for (int i = 4; i < 7; ++i)
		out[i] = v[i] * step[0];
	for (int i = 7; i < 10; ++i)
		out[i] = v[i] * step[1];
	return out;
}

static s16 *compose(const struct race *r, const struct motion *mo,
		    const u32 weapon[4], int armed)
{
	u32 nb = r->nbones;
	s16 *frames = malloc((STEPS(nb) + 10 * mo->frames * nb) * sizeof(s16));
	float *one = malloc(10 * mo->frames * sizeof(float)), *steps;

	if (!frames || !one) {
		free(frames);
		free(one);
		return NULL;
	}
	steps = (float *)frames;
	for (u32 b = 0; b < nb; ++b) {
		const struct layer *from = layer_of(mo, weapon, armed, b);
		float most[2] = { 0.0f, 0.0f };

		for (u32 f = 0; f < mo->frames; ++f) {
			float *to = one + 10 * f;
			u32 ff = from && f >= from->frames ? from->frames - 1 :
							     f;

			if (from)
				track_frame(from->bone[b], ff, from->frames,
					    to);
			else
				memcpy(to, r->rest + 10 * b,
				       10 * sizeof(float));
			for (int i = 4; i < 10; ++i)
				most[i >= 7] =
					fmaxf(most[i >= 7], fabsf(to[i]));
		}
		for (int k = 0; k < 2; ++k)
			steps[2 * b + k] = most[k] > 0.0f ? most[k] / 32767.0f :
							    1.0f;
		for (u32 f = 0; f < mo->frames; ++f) {
			s16 *v = frames + STEPS(nb) + 10 * (f * nb + b);
			const float *from_f = one + 10 * f;

			for (int i = 0; i < 4; ++i)
				v[i] = to_s16(from_f[i], Q_STEP);
			for (int i = 4; i < 10; ++i)
				v[i] = to_s16(from_f[i],
					      steps[2 * b + (i >= 7)]);
		}
	}
	free(one);
	return frames;
}

/* k's unrest, from bone 0 of its idle's first frame */
static void unrest_from(struct kind *k)
{
	float first[10];

	unrest_of(k->unrest,
		  unpack(k->frames[GEAR_IDLE], k->r->nbones, 0, 0, first));
}

/* each motion's place in a player's battle file, plus one; 0 if not */
static const u8 g_in_battle[GEAR_MOTIONS] = {
	[GEAR_BATTLE] = 1,     [GEAR_ATTACK] = 2, [GEAR_ATTACK2] = 3,
	[GEAR_ATTACK3] = 4,    [GEAR_DRAW] = 5,	  [GEAR_SHEATHE] = 6,
	[GEAR_BATTLE_RUN] = 7,
};

/*
 * A kind's motion: a model's from its race file, a player's battle
 * motions from its battle file, its extra motions from its race's extra
 * file; NULL when it has none, or while it is read
 */
/* the entry of key, value and name in evactions.pak's index, or -1 */
static int pak_entry(u32 key, u32 value, const char name[4])
{
	int lo = 0, hi = (int)g_nactions;

	while (lo < hi) {
		int mid = (lo + hi) / 2;
		const u8 *e = g_aindex + PAK_ENTRY * mid;
		u32 k, v;
		int c;

		memcpy(&k, e, 4);
		memcpy(&v, e + 4, 4);
		c = k != key   ? (k < key ? -1 : 1) :
		    v != value ? (v < value ? -1 : 1) :
				 memcmp(e + 8, name, 4);
		if (!c)
			return mid;
		if (c < 0)
			lo = mid + 1;
		else
			hi = mid;
	}
	return -1;
}

/* whether a character of a kind of key plays or eases out of m */
static int pak_in_use(u32 key, int m)
{
	for (int i = 0; i < CHARS; ++i) {
		const struct gchar *c = &g_char[i];
		u32 k;

		if (!c->used || !c->kind)
			continue;
		k = c->kind->race ? (u32)c->kind->race :
				    PAK_MODEL + (u32)c->kind->model;
		if (k == key && (c->motion == m || c->once == m + 1 ||
				 (c->fade > 0.0f && c->from == m)))
			return 1;
	}
	return 0;
}

/*
 * An action of evactions.pak for a kind, asked for the first time: NULL
 * while it is read, or when there is none for it
 */
static const struct motion *pak_motion(struct kind *k, int m)
{
	u32 key = k->race ? (u32)k->race : PAK_MODEL + (u32)k->model;
	int x = m - GEAR_MOTIONS, e, free_slot = -1;
	struct pak_action *a;
	struct read *r;
	u32 at, bytes;

	for (int i = 0; i < PAK_ACTIONS; ++i) {
		a = &g_pak_action[i];
		if (a->blob && a->key == key && a->m == m) {
			a->posed = g_tick;
			return &a->mo;
		}
	}
	e = pak_entry(key, (g_extra_value[x] - 1) & ~MODEL_ACTION,
		      g_extra_name[x]);
	if (e < 0)
		return NULL;
	memcpy(&at, g_aindex + PAK_ENTRY * e + 12, 4);
	memcpy(&bytes, g_aindex + PAK_ENTRY * e + 16, 4);
	r = ask(FROM_PAK_ACTION, 0, (u32)e, at, bytes);
	if (!r || !read_done(r))
		return NULL;
	for (int i = 0; i < PAK_ACTIONS; ++i) {
		a = &g_pak_action[i];
		if (!a->blob) {
			free_slot = i;
			break;
		}
		if (!pak_in_use(a->key, a->m) &&
		    (free_slot < 0 || a->posed < g_pak_action[free_slot].posed))
			free_slot = i;
	}
	if (free_slot < 0) {
		free(taken(r));
		return NULL;
	}
	a = &g_pak_action[free_slot];
	if (a->blob) {
		for (int l = 0; l < LAYERS; ++l) {
			free(a->mo.layer[l].bone);
			a->mo.layer[l].bone = NULL;
		}
		free(a->blob);
	}
	a->blob = taken(r);
	if (!a->blob)
		return NULL;
	a->key = key;
	a->m = m;
	a->posed = g_tick;
	parse_motion(&a->mo, k->r->nbones, a->blob);
	return &a->mo;
}

/*
 * Whether a battle motion moves the body. One with only its weapon layer
 * would put the rest of the body in the skeleton's rest pose. It counts
 * as missing, so the first attack stands in for it.
 */
static int moves_body(const struct race *r, const struct motion *mo)
{
	for (int l = 0; l < 2; ++l)
		for (u32 b = 0; b < r->nbones; ++b)
			if (mo->layer[l].kinds && mo->layer[l].kinds[b])
				return 1;
	return 0;
}

static const struct motion *motion_of(struct kind *k, int m)
{
	const struct race *r = k->r;

	if (m >= GEAR_MOTIONS) {
		int x = m - GEAR_MOTIONS;

		if (x < EXTRA_NAMES && g_extra_value[x] &&
		    ((g_extra_value[x] - 1) & MODEL_ACTION || !k->race))
			return g_aindex ? pak_motion(k, m) : NULL;
		return k->race ? extra_motion(k->race, m) : NULL;
	}
	if (m < 0)
		return NULL;
	if (k->race && g_in_battle[m]) {
		r = battle_of(k);
		m = g_in_battle[m] - 1;
		if (!r)
			return NULL;
	}
	if (m < 0 || m >= (int)r->nmotions || !r->motion[m].frames)
		return NULL;
	if (r != k->r && !moves_body(r, &r->motion[m]))
		return NULL;
	return &r->motion[m];
}

extern u32 __ctru_heap_size;

static u32 heap_free(void)
{
	return __ctru_heap_size - (u32)mallinfo().uordblks;
}

/* whether a character whose kind has frames plays or eases out of m */
u32 heap_largest(void)
{
	u32 lo = 0, hi = heap_free();

	while (hi - lo > (16u << 10)) {
		u32 mid = lo + (hi - lo) / 2;
		void *p = malloc(mid);

		if (p)
			lo = mid;
		else
			hi = mid;
		free(p);
	}
	return lo;
}

/* a race's blob and its tracks' tables */
static u32 race_bytes(const struct race *r)
{
	u32 n = r->blob ? malloc_usable_size(r->blob) : 0;

	for (u32 m = 0; m < r->nmotions; ++m)
		for (int l = 0; l < LAYERS; ++l)
			if (r->motion[m].layer[l].bone)
				n += malloc_usable_size(
					r->motion[m].layer[l].bone);
	return n;
}

static int frames_in_use(s16 *const *frames, int m)
{
	for (int i = 0; i < CHARS; ++i) {
		const struct gchar *c = &g_char[i];

		if (c->used && c->kind && c->kind->frames == frames &&
		    (c->motion == m || c->once == m + 1 ||
		     (c->fade > 0.0f && c->from == m)))
			return 1;
	}
	return 0;
}

/*
 * A player's or a dressed NPC's frames, which kinds of one race share:
 * the same motion with the same weapon bones makes the same frames,
 * whatever else is worn. Each is freed when no kind holds it.
 */
struct pooled {
	const struct race *r;
	const struct motion *mo;
	u32 weapon[4];
	int armed;
	u32 refs;
	s16 *frames;
	struct pooled *next;
};
static struct pooled *g_pool;

static s16 *take_frames(const struct race *r, const struct motion *mo,
			const u32 weapon[4], int armed)
{
	struct pooled *p;
	s16 *f;

	for (p = g_pool; p; p = p->next)
		if (p->r == r && p->mo == mo && p->armed == armed &&
		    !memcmp(p->weapon, weapon, sizeof(p->weapon))) {
			++p->refs;
			return p->frames;
		}
	p = malloc(sizeof(*p));
	f = p ? compose(r, mo, weapon, armed) : NULL;
	if (!f) {
		free(p);
		return NULL;
	}
	p->r = r;
	p->mo = mo;
	memcpy(p->weapon, weapon, sizeof(p->weapon));
	p->armed = armed;
	p->refs = 1;
	p->frames = f;
	p->next = g_pool;
	g_pool = p;
	return f;
}

static void give_frames(s16 *f)
{
	for (struct pooled **at = &g_pool; f && *at; at = &(*at)->next)
		if ((*at)->frames == f) {
			struct pooled *p = *at;

			if (--p->refs)
				return;
			*at = p->next;
			free(p->frames);
			free(p);
			return;
		}
}

/* frames no character plays let go: a kind's own (pooled) or a race's */
static u32 trim(s16 **frames, int pooled)
{
	u32 freed = 0;

	for (int m = GEAR_IDLE + 1; m < GEAR_MOTIONS; ++m)
		if (frames[m] && !frames_in_use(frames, m)) {
			if (pooled)
				give_frames(frames[m]);
			else
				free(frames[m]);
			frames[m] = NULL;
			++freed;
		}
	return freed;
}

void gear_heap(struct gear_heap *h)
{
	memset(h, 0, sizeof(*h));
	for (struct pooled *p = g_pool; p; p = p->next)
		h->frames += malloc_usable_size(p->frames);
	for (struct shared_race *sr = g_shared; sr; sr = sr->next) {
		++h->nmodels;
		h->models += race_bytes(&sr->race);
		for (int m = 0; m < GEAR_MOTIONS; ++m)
			if (sr->frames[m])
				h->frames += malloc_usable_size(sr->frames[m]);
	}
	for (int race = 1; race <= BODIES; ++race) {
		h->players += race_bytes(&g_race[race]);
		for (int kind = 0; kind < 256; ++kind)
			if (g_battle[race][kind])
				h->players += race_bytes(g_battle[race][kind]);
	}
}

/*
 * The players' race and battle files no kind uses freed, when the heap is
 * short: read again when a character of the race comes. 1 when any were.
 */
static int let_go_files(void)
{
	int used[BODIES + 1] = { 0 }, freed = 0;
	u32 was = heap_free();

	for (int i = 0; i < KINDS; ++i)
		if (g_kind[i].used && g_kind[i].race >= 1 &&
		    g_kind[i].race <= BODIES)
			used[g_kind[i].race] = 1;
	for (int race = 1; race <= BODIES; ++race) {
		for (int kind = 0; kind < 256; ++kind) {
			struct race *b = g_battle[race][kind];
			int held = 0;

			if (!b ||
			    __atomic_load_n(&g_battle_state[race][kind],
					    __ATOMIC_ACQUIRE) != BATTLE_MADE)
				continue;
			for (int i = 0; i < KINDS && !held; ++i)
				held = g_kind[i].used && g_kind[i].battle == b;
			if (held)
				continue;
			free_layers(b);
			free(b->blob);
			free(b);
			g_battle[race][kind] = NULL;
			__atomic_store_n(&g_battle_state[race][kind],
					 BATTLE_NONE, __ATOMIC_RELEASE);
			freed = 1;
		}
		if (used[race] || !g_race[race].blob)
			continue;
		free_layers(&g_race[race]);
		free(g_race[race].blob);
		memset(&g_race[race], 0, sizeof(g_race[race]));
		free(g_bkinds[race]);
		g_bkinds[race] = NULL;
		g_nbkinds[race] = 0;
		free(g_rkinds[race]);
		g_rkinds[race] = NULL;
		g_nrkinds[race] = 0;
		freed = 1;
	}
	if (freed)
		log_line("players' files no one uses freed: %lu KB of heap\n",
			 (unsigned long)((heap_free() - was) >> 10));
	return freed;
}

/*
 * The composed frames no character plays freed, but the idles: made again
 * when next played. The heap holds them, and a kind's take up to half a
 * megabyte. 1 when any were freed.
 */
static int trim_frames(void)
{
	u32 was = heap_free(), freed = 0;

	for (int i = 0; i < KINDS; ++i)
		if (g_kind[i].used && g_kind[i].race)
			freed += trim(g_kind[i].own, 1);
	for (struct shared_race *sr = g_shared; sr; sr = sr->next)
		freed += trim(sr->frames, 0);
	if (freed)
		log_line("motions no one plays freed: %lu KB of heap\n",
			 (unsigned long)((heap_free() - was) >> 10));
	return freed != 0;
}

/*
 * A motion's frames, made the first time; NULL when the kind has none.
 * A player's battle motions have one last layer, the weapon's.
 */
static const s16 *frames_of(struct kind *k, int m)
{
	const struct motion *mo = m >= 0 && m < GEAR_MOTIONS ? motion_of(k, m) :
							       NULL;
	int armed = k->armed || (k->race && g_in_battle[m]);

	if (!mo)
		return NULL;
	for (int tries = 0; !k->frames[m] && tries < 2; ++tries) {
		if (tries && !trim_frames())
			break;
		k->frames[m] = k->race ?
				       take_frames(k->r, mo, k->weapon, armed) :
				       compose(k->r, mo, k->weapon, armed);
	}
	return k->frames[m];
}

/* whether a kind can play m now: an extra motion once it is read */
static int has_motion(struct kind *k, int m)
{
	return m < GEAR_MOTIONS ? frames_of(k, m) != NULL :
				  motion_of(k, m) != NULL;
}

/*
 * The motion that stands in for m: the idle for fishing's held motions
 * until they are read, and none for the other extra motions, which are
 * played once
 */
static int instead_of(int m)
{
	static const s8 instead[GEAR_MOTIONS] = {
		[GEAR_ATTACK] = -1,
		[GEAR_ATTACK2] = GEAR_ATTACK,
		[GEAR_ATTACK3] = GEAR_ATTACK,
		[GEAR_HIT] = -1,
		[GEAR_DIE] = -1,
		[GEAR_DRAW] = -1,
		[GEAR_SHEATHE] = -1,
		[GEAR_BATTLE_RUN] = GEAR_RUN,
		[GEAR_CAST_START] = -1,
		[GEAR_CAST] = GEAR_BATTLE,
		[GEAR_CAST_END] = -1,
		[GEAR_REST_START] = -1,
		[GEAR_REST] = GEAR_IDLE,
		[GEAR_REST_END] = -1,
		/* a race file from before logging out had its own */
		[GEAR_LOGOUT_START] = GEAR_REST_START,
		[GEAR_LOGOUT] = GEAR_REST,
		[GEAR_LOGOUT_END] = GEAR_REST_END,
		[GEAR_SYNTH_START] = -1,
		[GEAR_SYNTH] = GEAR_IDLE,
		[GEAR_FISH] = GEAR_IDLE,
	};

	if (m < GEAR_MOTIONS)
		return instead[m];
	switch (m) {
	case GEAR_FISH_WAIT:
	case GEAR_FISH_FIGHT:
	case GEAR_FISH_FIGHT2:
	case GEAR_FISH_FIGHT3:
	case GEAR_FISH_DONE:
	case GEAR_FISH_BROKEN:
		return GEAR_IDLE;
	}
	return -1;
}

/*
 * The motion a kind plays for m: m, or the one that stands in for it,
 * or -1 for a motion played once that has none
 */
static int playable(struct kind *k, int m)
{
	while (m > GEAR_IDLE && !has_motion(k, m))
		m = instead_of(m);
	return m;
}

static struct kind *free_kind(void)
{
	for (int i = 0; i < KINDS; ++i)
		if (!g_kind[i].used) {
			memset(&g_kind[i], 0, sizeof(g_kind[i]));
			return &g_kind[i];
		}
	return NULL;
}

/*
 * The linear memory a new kind of character leaves free; the zone's
 * cells stream in what is left, and would be dropped where they show
 * (zone_main.c's make_room). Past it, what no one shows is freed, then
 * the characters farther from g_focus than the new one are let go. It
 * is 2 MB above the cells' own reserve (zone_main.c's GEO_RESERVE), with
 * room for a model's entry while it is read. A title with less linear
 * memory sets KIND_FLOOR_MB lower.
 */
#ifndef KIND_FLOOR_MB
#define KIND_FLOOR_MB 8u
#endif
#define KIND_FLOOR (KIND_FLOOR_MB << 20)
/*
 * The heap a new kind leaves free: a model's race file is copied into it,
 * up to about 400 KB, and its motions are composed there. Under it, the
 * motions no one plays are freed first (trim_frames), then the players'
 * files no kind uses (let_go_files).
 */
#define HEAP_FLOOR (3u << 19)
/* frames the GPU may still be drawing a piece in after it is let go */
#define GPU_FRAMES 3
/* so two as near as each other do not take each other's place */
#define NEARER 2.0f

static float g_focus[3];
static int g_swept = 1; /* nothing let go since the last sweep */

static int kind_in_use(const struct kind *k)
{
	for (int i = 0; i < CHARS; ++i)
		if (g_char[i].used && g_char[i].kind == k)
			return 1;
	return 0;
}

static int piece_in_use(const struct piece *p)
{
	for (int i = 0; i < KINDS; ++i)
		for (int s = 0; g_kind[i].used && s < SLOTS; ++s)
			if (g_kind[i].piece[s] == p)
				return 1;
	return 0;
}

/* 1 to keep p, which no kind uses: the GPU may draw it yet */
static int still_drawn(const struct piece *p, int *left)
{
	if (p->drawn + GPU_FRAMES <= g_tick && p != g_job.piece)
		return 0;
	*left = 1;
	return 1;
}

static int tex_in_use(u16 t)
{
	for (const struct piece *p = g_pieces; p; p = p->next)
		for (u32 i = 0; i < p->ntex && i < PIECE_TEXTURES; ++i)
			if (p->tex[i] == t)
				return 1;
	for (const struct model *m = g_models; m; m = m->next)
		for (u32 i = 0; i < m->piece.ntex && i < PIECE_TEXTURES; ++i)
			if (m->piece.tex[i] == t)
				return 1;
	return 0;
}

/* the kinds no character shows, and what only they used, freed */
static void sweep(void)
{
	int left = 0;

	if (g_swept)
		return;
	for (int i = 0; i < KINDS; ++i) {
		struct kind *k = &g_kind[i];

		if (!k->used || kind_in_use(k))
			continue;
		for (int m = 0; m < GEAR_MOTIONS; ++m)
			give_frames(k->own[m]);
		memset(k, 0, sizeof(*k));
	}
	for (struct piece **at = &g_pieces; *at;) {
		struct piece *p = *at;

		if (piece_in_use(p) || still_drawn(p, &left)) {
			at = &p->next;
			continue;
		}
		*at = p->next;
		linearFree(p->blob);
		free(p);
	}
	for (struct model **at = &g_models; *at;) {
		struct model *m = *at;

		if (piece_in_use(&m->piece) || still_drawn(&m->piece, &left)) {
			at = &m->next;
			continue;
		}
		*at = m->next;
		free_model(m);
	}
	for (u32 i = 0; i < g_ntex; ++i)
		if (g_tex[i].tex && !tex_in_use((u16)(i + 1))) {
			C3D_TexDelete(g_tex[i].tex);
			free(g_tex[i].tex);
			g_tex[i].tex = NULL;
		}
	/* pieces the GPU had then: swept again later */
	g_swept = !left;
}

static float far_from_focus(const float *at)
{
	float dx = at[0] - g_focus[0], dz = at[2] - g_focus[2];

	return dx * dx + dz * dz;
}

/* set when make_kind or model_kind made none as the card is read yet */
static int g_waiting;
static int (*g_room_hook)(void);
static int (*g_kept)(u32 id);

void gear_room_hook(int (*make_room)(void))
{
	g_room_hook = make_room;
}

void gear_kept_hook(int (*kept)(u32 id))
{
	g_kept = kept;
}

/* whether another character shows c's kind, which letting c go keeps */
static int kind_shared(const struct gchar *c)
{
	for (int i = 0; i < CHARS; ++i)
		if (&g_char[i] != c && g_char[i].used &&
		    g_char[i].kind == c->kind)
			return 1;
	return 0;
}

/*
 * The character farthest from the focus and farther than most, of a kind
 * no other shows, kept ones (gear_kept_hook) only if keep is 0; NULL for
 * none
 */
static struct gchar *farthest(float most, int keep)
{
	struct gchar *far = NULL;

	for (int i = 0; i < CHARS; ++i) {
		const struct gchar *c = &g_char[i];
		float e;

		if (!c->used || (keep && g_kept && g_kept(c->id)) ||
		    kind_shared(c))
			continue;
		e = far_from_focus(g_char[i].root + 12);
		if (e > most) {
			most = e;
			far = &g_char[i];
		}
	}
	return far;
}

static int short_of_room(void)
{
	return linearSpaceFree() < KIND_FLOOR || heap_free() < HEAP_FLOOR;
}

/*
 * Room for a new kind, for a character standing where at says, or 0.
 * What gear_room_hook gives up goes first: while it frees some, the kind
 * waits (g_waiting) rather than letting characters go. So do the motions
 * no one plays. Then the characters farther than it go, farthest first,
 * ours last, one a frame: what the GPU may still draw is freed a few
 * frames later, and the kind waits for it.
 */
static int room_for_kind(const float *at)
{
	float d = far_from_focus(at);

	sweep();
	if (heap_free() < HEAP_FLOOR) {
		trim_frames();
		let_go_files();
	}
	if (linearSpaceFree() < KIND_FLOOR && g_room_hook && g_room_hook()) {
		g_waiting = 1;
		return 0;
	}
	if (short_of_room()) {
		float most = (sqrtf(d) + NEARER) * (sqrtf(d) + NEARER);
		struct gchar *far;

		if (!g_swept) {
			g_waiting = 1;
			return 0;
		}
		far = farthest(most, 1);
		if (!far)
			far = farthest(most, 0);
		if (!far)
			return 0;
		far->used = 0;
		g_swept = 0;
		sweep();
		if (short_of_room()) {
			g_waiting = 1;
			return 0;
		}
	}
	return 1;
}

void gear_focus(const float at[3])
{
	memcpy(g_focus, at, sizeof(g_focus));
}

/* 1 when every piece of a Look is read, else the reader asked for them */
static int pieces_read(int race, const u16 look[SLOTS])
{
	int read = 1;

	for (int slot = 0; slot < SLOTS; ++slot) {
		u32 model = look[slot] & 0xfff, number;

		if (slot >= 6 && !model)
			continue;
		number = gear_file(race, slot, model);
		if (number && load_piece(number) == &g_wait_piece)
			read = 0;
	}
	return read;
}

static struct kind *make_kind(int race, const u16 look[SLOTS], const float *at)
{
	struct kind *k = NULL;
	struct race *r;
	u32 weapon[4] = { 0 };
	int armed = (look[6] & 0xfff) != 0;

	for (int i = 0; i < KINDS; ++i)
		if (g_kind[i].used && g_kind[i].race == race &&
		    !memcmp(g_kind[i].look, look, sizeof(g_kind[i].look)))
			return &g_kind[i];
	if (!room_for_kind(at) || race < 1 || race > BODIES || !load_race(race))
		return NULL;
	if (!pieces_read(race, look)) {
		g_waiting = 1;
		return NULL;
	}
	k = free_kind();
	if (!k)
		return NULL;
	r = &g_race[race];
	k->frames = k->own;
	k->race = race;
	k->model = -1;
	k->r = r;
	memcpy(k->look, look, sizeof(k->look));
	k->armed = armed;
	for (int slot = 0; slot < SLOTS; ++slot) {
		u32 model = look[slot] & 0xfff, number;

		/* an empty hand draws nothing */
		if (slot >= 6 && !model)
			continue;
		number = gear_file(race, slot, model);
		k->piece[slot] = number ? load_piece(number) : NULL;
		if (!k->piece[slot])
			continue;
		/*
		 * a weapon hung from bone 0 alone is a placeholder of three
		 * vertices, which the game does not show: left out
		 */
		if (slot >= 6 && k->piece[slot]->bones[0] == 1 &&
		    !k->piece[slot]->bones[1] && !k->piece[slot]->bones[2] &&
		    !k->piece[slot]->bones[3]) {
			k->piece[slot] = NULL;
			continue;
		}
		k->hidden |= k->piece[slot]->hides;
		if (slot >= 6)
			for (int i = 0; i < 4; ++i)
				weapon[i] |= k->piece[slot]->bones[i];
	}
	/*
	 * a weapon's bones and their parents: a Mithra's main hand hangs from
	 * bone 84, which its parent 83's scaled element places
	 */
	for (u32 b = r->nbones; b-- > 1;)
		if ((weapon[b / 32] >> (b % 32)) & 1) {
			u32 p = r->parents[b];

			weapon[p / 32] |= 1u << (p % 32);
		}
	memcpy(k->weapon, weapon, sizeof(weapon));
	if (!frames_of(k, GEAR_IDLE))
		return NULL;
	unrest_from(k);
	k->scale = race == 8 ? GALKA_SCALE : 1.0f;
	k->used = 1;
	return k;
}

/*
 * A model's kind. Its motions keep every element, the scaled ones too: a
 * monster's are its own, where a player's belong to its weapons.
 */
static struct kind *model_kind(int model, const float *at)
{
	struct model *m;
	struct kind *k;

	for (int i = 0; i < KINDS; ++i)
		if (g_kind[i].used && g_kind[i].model == model)
			return &g_kind[i];
	if (model >= 0 && model_failed_now((u32)model))
		return NULL;
	if (!room_for_kind(at)) {
		if (!g_waiting)
			kind_failed(model, "no room, none farther to let go",
				    0);
		return NULL;
	}
	m = load_model((u32)model);
	if (m == &g_wait_model) {
		g_waiting = 1;
		return NULL;
	}
	k = m ? free_kind() : NULL;
	if (!k)
		return NULL;
	k->model = model;
	k->r = &m->sr->race;
	k->frames = m->sr->frames;
	k->piece[0] = &m->piece;
	memset(k->weapon, 0xff, sizeof(k->weapon));
	if (!frames_of(k, GEAR_IDLE)) {
		kind_failed(model, "its idle not made", 0);
		return NULL;
	}
	unrest_from(k);
	k->scale = 1.0f;
	k->used = 1;
	return k;
}

static void shut(FILE **f)
{
	if (*f)
		fclose(*f);
	*f = NULL;
}

/* a pak of models: its file, with its index and count; NULL when none */
static FILE *open_models(const char *path, u32 **index, u32 *count)
{
	FILE *f = fopen(path, "rb");
	u8 head[16];

	*count = 0;
	if (!f)
		return NULL;
	if (fread(head, 1, 16, f) == 16 && !memcmp(head, "XMPK0001", 8)) {
		memcpy(count, head + 8, 4);
		*index = malloc(12 * (size_t)*count);
		if (!*index || fread(*index, 12, *count, f) != *count)
			*count = 0;
	}
	return f;
}

/* the data set's tables and archives */
static int open_data(void)
{
	char path[160];
	u8 *t, head[16];
	size_t size = 0, n;
	FILE *f;

	data_path(path, sizeof(path), "tables.bin");
	t = read_all(path, &size, 0);
	/* "XT3T0001" has the eight races, "XT3T0002" the children's too */
	n = t && size >= 8 && !memcmp(t, "XT3T0002", 8) ? BODIES : RACES;
	if (!t || size != 8 + 4 * (n + 1) + n * sizeof(g_gear[0]) ||
	    (memcmp(t, "XT3T0001", 8) && n == RACES)) {
		free(t);
		return 0;
	}
	memcpy(g_race_files, t + 8, 4 * (n + 1));
	memcpy(g_gear, t + 8 + 4 * (n + 1), n * sizeof(g_gear[0]));
	free(t);
	data_path(path, sizeof(path), "gear.pak");
	g_pak = fopen(path, "rb");
	if (!g_pak || fread(head, 1, 16, g_pak) != 16 ||
	    memcmp(head, "XGPK0001", 8))
		return 0;
	memcpy(&g_npieces, head + 8, 4);
	g_index = malloc(12 * (size_t)g_npieces);
	if (!g_index || fread(g_index, 12, g_npieces, g_pak) != g_npieces)
		return 0;
	/*
	 * the models and mounts are there when tools/model3ds.py and
	 * tools/mounts3ds.py have made them
	 */
	data_path(path, sizeof(path), "model.pak");
	g_mpak = open_models(path, &g_mindex, &g_nmodels);
	data_path(path, sizeof(path), "mounts.pak");
	f = open_models(path, &g_uindex, &g_nmounts);
	shut(&f);
	/* which models share a race file (tools/families3ds.py) */
	data_path(path, sizeof(path), "families.bin");
	free(g_family);
	g_family = read_all(path, &size, 0);
	g_nfamily = 0;
	if (g_family && size >= 12 && !memcmp(g_family, "XMFA0001", 8)) {
		memcpy(&g_nfamily, (u8 *)g_family + 8, 4);
		if (12 + 2 * (size_t)g_nfamily > size)
			g_nfamily = 0;
	}
	data_path(path, sizeof(path), "evactions.pak");
	f = io_fopen(path, "rb");
	if (f && fread(head, 1, 12, f) == 12 &&
	    !memcmp(head, "XEAP0001", 8)) {
		memcpy(&g_nactions, head + 8, 4);
		g_aindex = malloc(PAK_ENTRY * (size_t)g_nactions);
		if (!g_aindex || fread(g_aindex, PAK_ENTRY, g_nactions,
				       f) != g_nactions) {
			free(g_aindex);
			g_aindex = NULL;
			g_nactions = 0;
		}
	}
	shut(&f);
	data_path(path, sizeof(path), "mounts.bin");
	t = read_all(path, &size, 0);
	if (t && size >= 12 && !memcmp(t, "XM3S0003", 8)) {
		memcpy(&g_seats, t + 8, 4);
		if (g_seats > MOUNTS)
			g_seats = MOUNTS;
		if (size < 12 + g_seats * sizeof(g_seat[0]))
			g_seats = 0;
		memcpy(g_seat, t + 12, g_seats * sizeof(g_seat[0]));
	}
	free(t);
	return 1;
}

static void close_data(void)
{
	shut(&g_pak);
	shut(&g_mpak);
	/* the reader's, of the data set let go */
	io_lock();
	for (int i = 0; i < EXTRA_OPEN; i++)
		shut(&g_extra_open[i].f);
	io_unlock();
	free(g_index);
	g_index = NULL;
	free(g_mindex);
	g_mindex = NULL;
	free(g_uindex);
	g_uindex = NULL;
	free(g_aindex);
	g_aindex = NULL;
	g_npieces = 0;
	g_nmodels = 0;
	g_nmounts = 0;
	g_nactions = 0;
	g_seats = 0;
}

int gear_reopen(void)
{
	close_data();
	return open_data();
}

int gear_open(void)
{
	size_t size = 0;
	u32 *bin;

	if (!g_battle_reader) {
		s32 prio = 0x30;

		LightEvent_Init(&g_battle_event, RESET_ONESHOT);
		svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
		/*
		 * on the New 3DS's third core, else above the main thread on
		 * its own: it mostly waits on the card
		 */
		g_battle_reader = threadCreate(battle_reader, NULL, 32 * 1024,
					       prio - 1, 2, false);
		if (!g_battle_reader)
			g_battle_reader = threadCreate(battle_reader, NULL,
						       32 * 1024, prio - 1, -2,
						       false);
	}
	if (!open_data())
		return 0;
	bin = read_all("romfs:/chars.shbin", &size, 0);
	if (!bin)
		return 0;
	g_dvlb = DVLB_ParseFile(bin, size);
	shaderProgramInit(&g_prog);
	shaderProgramSetVsh(&g_prog, &g_dvlb->DVLE[0]);
	g_u_proj = shaderInstanceGetUniformLocation(g_prog.vertexShader,
						    "projection");
	g_u_view = shaderInstanceGetUniformLocation(g_prog.vertexShader,
						    "modelView");
	g_u_bones =
		shaderInstanceGetUniformLocation(g_prog.vertexShader, "bones");
	g_u_light =
		shaderInstanceGetUniformLocation(g_prog.vertexShader, "light");
	g_u_colour = shaderInstanceGetUniformLocation(g_prog.vertexShader,
						      "colour");
	printf("gear: %lu pieces, %lu models\n", g_npieces, g_nmodels);
	g_open = 1;
	return 1;
}

/* bone 0's world matrix: at the place, turned pi/2 - yaw (char3ds.py) */
static void standing(float *m, const float at[3], float yaw, float scale)
{
	float a = 1.5707963f - yaw, c = cosf(a) * scale, s = sinf(a) * scale;

	memset(m, 0, 16 * sizeof(float));
	m[0] = c;
	m[2] = s;
	m[5] = scale;
	m[8] = -s;
	m[10] = c;
	m[12] = at[0];
	m[13] = at[1];
	m[14] = at[2];
	m[15] = 1.0f;
}

/* id's character, or a free one for it; NULL when there is none */
static struct gchar *char_of(u32 id)
{
	struct gchar *free_slot = NULL;

	for (int i = 0; i < CHARS; ++i) {
		if (g_char[i].used && g_char[i].id == id)
			return &g_char[i];
		if (!g_char[i].used && !free_slot)
			free_slot = &g_char[i];
	}
	if (free_slot) {
		free(free_slot->rows);
		memset(free_slot, 0, sizeof(*free_slot));
		free_slot->id = id;
	}
	return free_slot;
}

/*
 * how long a character takes to ease from one motion into the next, and
 * into a blow, a hit or dying, which must not lag
 */
#define BLEND 0.2f
#define QUICK_BLEND 0.08f

/* the character eases out of what it shows now, if it was posed */
static void ease_out(struct gchar *c)
{
	if (!c->posed)
		return;
	c->from = c->once ? c->once - 1 : c->motion;
	c->from_time = c->time;
	c->fade = 1.0f;
	c->fade_for = BLEND;
}

static int moving(int m)
{
	return m == GEAR_WALK || m == GEAR_RUN || m == GEAR_BATTLE_RUN;
}

/* a motion played once that walking off does not cut short */
static int keeps_going(int m)
{
	return m == GEAR_DIE || m == GEAR_ATTACK || m == GEAR_ATTACK2 ||
	       m == GEAR_ATTACK3;
}

/* motion m played once from its start */
static void start_once(struct gchar *c, int m)
{
	ease_out(c);
	if (m == GEAR_HIT || m == GEAR_DIE || m == GEAR_ATTACK ||
	    m == GEAR_ATTACK2 || m == GEAR_ATTACK3)
		c->fade_for = QUICK_BLEND;
	c->once = m + 1;
	c->time = 0.0f;
	c->wanted = 0;
}

static int place(struct gchar *c, struct kind *k, const float at[3], float yaw,
		 int motion, float rate)
{
	float w[16];

	if (!k)
		return 0;
	if (c->kind != k) {
		c->kind = k;
		free(c->rows);
		c->rows = malloc(3 * k->r->nbones * sizeof(C3D_FVec));
		c->time = (float)(c->id % 97) * 0.618034f;
		c->posed = 0;
		c->once = 0;
		c->wanted = 0;
		c->fade = 0.0f;
	}
	if (motion < 0 || motion >= GEAR_MOTIONS + g_extra_names)
		motion = GEAR_IDLE;
	/* setting off cuts short what plays once, but for an attack or dying */
	if (moving(motion)) {
		c->wanted = 0;
		if (c->once && !keeps_going(c->once - 1)) {
			ease_out(c);
			c->once = 0;
			c->time = 0.0f;
		}
	}
	/* a new motion starts from its first frame, after one played once */
	c->asked = motion;
	motion = playable(k, motion);
	if (motion < 0)
		motion = GEAR_IDLE;
	if (motion != c->motion) {
		if (!c->once) {
			ease_out(c);
			c->time = 0.0f;
		}
		c->motion = motion;
	}
	c->rate = rate > 0.0f ? rate : 1.0f;
	standing(w, at, yaw, k->scale * (c->size > 0.0f ? c->size : 1.0f));
	mat_mul(c->root, k->unrest, w);
	c->used = 1;
	return 1;
}

/* a model's family (families.bin): 0 for none */
static u16 family_of(int model)
{
	return model >= 0 && (u32)model < g_nfamily ? g_family[6 + model] : 0;
}

/*
 * A kind made already that stands in for one with no room: a model of
 * the same family, whose skeleton and motions are the same (a Quadav of
 * another colour), or for gear one of the same race in other clothes.
 * NULL for none.
 */
static struct kind *stand_in(int race, int model)
{
	u16 family = race ? 0 : family_of(model);

	if (!race && !family)
		return NULL;
	for (int i = 0; i < KINDS; ++i) {
		struct kind *k = &g_kind[i];
		int same = race ? k->race == race :
				  !k->race && family_of(k->model) == family;

		if (k->used && same)
			return k;
	}
	return NULL;
}

/* c's kind, k, or one standing in for it while k has no room */
static int place_or_stand_in(struct gchar *c, struct kind *k, int race,
			     int model, const float at[3], float yaw,
			     int motion, float rate)
{
	int standing = !k;

	if (!k)
		k = stand_in(race, model);
	if (!k)
		return 0;
	if (standing && !c->stood_in)
		log_line("%lu: stands in for %s %d\n", (unsigned long)c->id,
			 race ? "race" : "model", race ? race : model);
	c->stood_in = (u8)standing;
	return place(c, k, at, yaw, motion, rate);
}

int gear_set(u32 id, int race, const u16 look[9], const float at[3], float yaw,
	     int motion, float rate)
{
	struct gchar *c = g_open ? char_of(id) : NULL;
	struct kind *k;

	if (!c)
		return 0;
	k = c->kind;
	if (!k || k->race != race || memcmp(k->look, look, sizeof(k->look))) {
		g_waiting = 0;
		k = make_kind(race, look, at);
		/* until it is read: as it was, or not shown yet */
		if (!k && g_waiting)
			return c->kind ? place(c, c->kind, at, yaw, motion,
					       rate) :
					 1;
	}
	return place_or_stand_in(c, k, race, -1, at, yaw, motion, rate);
}

int gear_set_model(u32 id, int model, const float at[3], float yaw, int motion,
		   float rate)
{
	struct gchar *c = g_open ? char_of(id) : NULL;
	struct kind *k;

	if (!c)
		return 0;
	k = c->kind;
	if (!k || k->model != model) {
		g_waiting = 0;
		k = model_kind(model, at);
		if (!k && g_waiting)
			return c->kind ? place(c, c->kind, at, yaw, motion,
					       rate) :
					 1;
	}
	return place_or_stand_in(c, k, 0, model, at, yaw, motion, rate);
}

void gear_size(u32 id, float size)
{
	for (int i = 0; i < CHARS; ++i)
		if (g_char[i].used && g_char[i].id == id)
			g_char[i].size = size;
}

int gear_set_mount(u32 id, int mount, const float at[3], float yaw, int motion,
		   float rate, float size)
{
	struct gchar *c = g_open ? char_of(id) : NULL;

	if (c)
		c->size = size;
	return gear_set_model(id, (int)(MOUNT_MODEL + (u32)mount), at, yaw,
			      motion, rate);
}

int gear_rider(int mount, int race, struct gear_seat *out)
{
	const struct seat *s;

	if (mount < 0 || (u32)mount >= g_seats || race < 1 || race > RACES)
		return -1;
	s = &g_seat[mount][race - 1];
	if (s->set > 7)
		return -1;
	out->seat_bone = s->seat_bone;
	out->sit_bone = s->sit_bone;
	memcpy(out->off, s->off, sizeof(s->off));
	memcpy(out->seat, s->seat, sizeof(s->seat));
	memcpy(out->sit, s->sit, sizeof(s->sit));
	out->turn = s->turn;
	out->size = s->size;
	return s->set;
}

int gear_point(u32 id, int bone, const float off[3], float out[3])
{
	for (int i = 0; i < CHARS; ++i) {
		const struct gchar *c = &g_char[i];
		const C3D_FVec *r;

		if (!c->used || c->id != id || !c->posed || !c->kind ||
		    bone < 0 || (u32)bone >= c->kind->r->nbones)
			continue;
		r = c->rows + 3 * bone;
		for (int k = 0; k < 3; ++k)
			out[k] = r[k].x * off[0] + r[k].y * off[1] +
				 r[k].z * off[2] + r[k].w;
		return 1;
	}
	return 0;
}

float gear_top(u32 id)
{
	float top = 0.0f;

	for (int i = 0; i < CHARS; ++i) {
		const struct gchar *c = &g_char[i];

		if (!c->used || c->id != id || !c->kind || !c->rows ||
		    !c->posed)
			continue;
		for (u32 k = 0; k < c->kind->r->nbones; ++k) {
			float h = c->rows[3 * k + 1].w - c->root[13];

			if (fabsf(h) > fabsf(top))
				top = h;
		}
		break;
	}
	return top;
}

static int by_depth(const void *a, const void *b)
{
	float d = *(const float *)a - *(const float *)b;

	return (d > 0.0f) - (d < 0.0f);
}

/*
 * A body's edge, by how far out most of its bones are. The farthest few
 * are left out: some skeletons have bones that nothing hangs from, far
 * from the body.
 */
#define WIDTH 1.4f
#define WIDTH_BONES 0.8f
#define WIDTH_LEAST 0.25f
#define WIDTH_MOST 2.0f

float gear_width(u32 id)
{
	static float out[MAX_BONES];

	for (int i = 0; i < CHARS; ++i) {
		const struct gchar *c = &g_char[i];
		u32 nb;

		if (!c->used || c->id != id || !c->kind || !c->rows ||
		    !c->posed)
			continue;
		nb = c->kind->r->nbones;
		nb = nb < MAX_BONES ? nb : MAX_BONES;
		if (!nb)
			break;
		for (u32 k = 0; k < nb; ++k)
			out[k] = hypotf(c->rows[3 * k].w - c->root[12],
					c->rows[3 * k + 2].w - c->root[14]);
		qsort(out, nb, sizeof(*out), by_depth);
		return fminf(WIDTH_MOST,
			     fmaxf(WIDTH_LEAST,
				   WIDTH * out[(u32)(WIDTH_BONES * nb)]));
	}
	return 0.0f;
}

void gear_tint(u32 id, u32 rgb, float amount)
{
	u8 k = (u8)(fminf(1.0f, fmaxf(0.0f, amount)) * 255.0f);
	u32 r = ((rgb >> 16) & 0xFF) * k / 255,
	    g = ((rgb >> 8) & 0xFF) * k / 255;
	u32 b = (rgb & 0xFF) * k / 255;

	for (int i = 0; i < CHARS; ++i)
		if (g_char[i].used && g_char[i].id == id)
			g_char[i].tint =
				k ? 0xFF000000u | b << 16 | g << 8 | r : 0;
}

int gear_play(u32 id, int motion)
{
	for (int i = 0; i < CHARS; ++i) {
		struct gchar *c = &g_char[i];

		int m;

		if (!c->used || c->id != id || !c->kind)
			continue;
		if (motion < 0 || motion >= GEAR_MOTIONS + g_extra_names)
			return 0;
		m = playable(c->kind, motion);
		if (m >= 0) {
			start_once(c, m);
			return 1;
		}
		/* an extra motion plays once it is read, if that is soon */
		if (motion >= GEAR_MOTIONS) {
			c->wanted = motion + 1;
			c->wait_until = g_tick + WANT_FRAMES;
			return 1;
		}
		/* a hit with no motion of its own still ends an emote */
		if (motion == GEAR_HIT && c->once > GEAR_MOTIONS) {
			ease_out(c);
			c->once = 0;
			c->time = 0.0f;
		}
		return 0;
	}
	return 0;
}

void gear_still(u32 id)
{
	for (int i = 0; i < CHARS; ++i) {
		struct gchar *c = &g_char[i];

		if (!c->used || c->id != id || !c->kind)
			continue;
		c->wanted = 0;
		if (c->once) {
			ease_out(c);
			c->once = 0;
			c->time = 0.0f;
		}
	}
}

void gear_hold_end(u32 id, int on)
{
	for (int i = 0; i < CHARS; ++i)
		if (g_char[i].used && g_char[i].id == id)
			g_char[i].to_end = (u8) !!on;
}

int gear_now(u32 id, float *time)
{
	for (int i = 0; i < CHARS; ++i) {
		const struct gchar *c = &g_char[i];

		if (!c->used || c->id != id || !c->kind)
			continue;
		*time = c->time;
		return c->once ? c->once - 1 : c->motion;
	}
	return -1;
}

void gear_time(u32 id, float time)
{
	for (int i = 0; i < CHARS; ++i)
		if (g_char[i].used && g_char[i].id == id && !g_char[i].once)
			g_char[i].time = time;
}

void gear_hide(u32 id, int hidden)
{
	for (int i = 0; i < CHARS; ++i)
		if (g_char[i].used && g_char[i].id == id)
			g_char[i].hidden = (u8)hidden;
}

int gear_busy(u32 id)
{
	for (int i = 0; i < CHARS; ++i)
		if (g_char[i].used && g_char[i].id == id)
			return g_char[i].once != 0;
	return 0;
}

void gear_clear(void)
{
	drop_reads();
	drop_normals();
	for (int i = 0; i < CHARS; ++i) {
		free(g_char[i].rows);
		memset(&g_char[i], 0, sizeof(g_char[i]));
	}
	for (int i = 0; i < KINDS; ++i) {
		for (int m = 0; m < GEAR_MOTIONS; ++m)
			give_frames(g_kind[i].own[m]);
		memset(&g_kind[i], 0, sizeof(g_kind[i]));
	}
	while (g_models) {
		struct model *m = g_models;

		g_models = m->next;
		free_model(m);
	}
	while (g_pieces) {
		struct piece *p = g_pieces;

		g_pieces = p->next;
		linearFree(p->blob);
		free(p);
	}
	for (u32 i = 0; i < g_ntex; ++i) {
		if (g_tex[i].tex)
			C3D_TexDelete(g_tex[i].tex);
		free(g_tex[i].tex);
		g_tex[i].tex = NULL;
	}
	g_ntex = 0;
}

void gear_remove(u32 id)
{
	for (int i = 0; i < CHARS; ++i)
		if (g_char[i].used && g_char[i].id == id) {
			g_char[i].used = 0;
			g_swept = 0;
		}
}

int gear_shown(u32 id)
{
	for (int i = 0; i < CHARS; ++i)
		if (g_char[i].used && g_char[i].id == id)
			return g_char[i].kind != NULL;
	return 0;
}

void gear_counts(u32 *characters, u32 *kinds)
{
	*characters = *kinds = 0;
	for (int i = 0; i < CHARS; ++i)
		*characters += g_char[i].used;
	for (int i = 0; i < KINDS; ++i)
		*kinds += g_kind[i].used;
}

/*
 * a bone's rotation, offset and scale a of the way from f0 to f1, the
 * rotation by normalized lerp
 */
static void mix(float *out, const float *f0, const float *f1, float a)
{
	float n = 0.0f, dot = 0.0f;

	for (int i = 0; i < 4; ++i)
		dot += f0[i] * f1[i];
	for (int i = 0; i < 4; ++i) {
		out[i] = f0[i] + a * ((dot < 0.0f ? -f1[i] : f1[i]) - f0[i]);
		n += out[i] * out[i];
	}
	n = n > 0.0f ? 1.0f / sqrtf(n) : 1.0f;
	for (int i = 0; i < 4; ++i)
		out[i] *= n;
	for (int i = 4; i < 10; ++i)
		out[i] = f0[i] + a * (f1[i] - f0[i]);
}

/* as anim.c's local_of: a bone's local transform as 3 rows of 4 */
static void local_of(float *l, const float *f)
{
	float x = f[0], y = f[1], z = f[2], w = f[3];
	const float *t = f + 4, *s = f + 7;

	l[0] = (1 - 2 * (y * y + z * z)) * s[0];
	l[1] = 2 * (x * y - z * w) * s[1];
	l[2] = 2 * (x * z + y * w) * s[2];
	l[3] = t[0];
	l[4] = 2 * (x * y + z * w) * s[0];
	l[5] = (1 - 2 * (x * x + z * z)) * s[1];
	l[6] = 2 * (y * z - x * w) * s[2];
	l[7] = t[1];
	l[8] = 2 * (x * z - y * w) * s[0];
	l[9] = 2 * (y * z + x * w) * s[1];
	l[10] = (1 - 2 * (x * x + y * y)) * s[2];
	l[11] = t[2];
}

/*
 * Bone b at frame f of a kind's motion m: from its frames, or for an
 * extra motion from its track, into buf
 */
static const float *bone_at(const struct kind *k, int m,
			    const struct motion *mo, u32 f, u32 b, float *buf)
{
	const struct layer *y;

	if (m < GEAR_MOTIONS && !k->frames[m])
		return k->r->rest + 10 * b;
	if (m < GEAR_MOTIONS)
		return unpack(k->frames[m], k->r->nbones, f, b, buf);
	y = layer_of(mo, k->weapon, k->armed, b);
	if (!y)
		return k->r->rest + 10 * b;
	track_frame(y->bone[b], f < y->frames ? f : y->frames - 1, y->frames,
		    buf);
	return buf;
}

/* whether motion mo moves bone b of kind k */
static int moves(const struct kind *k, const struct motion *mo, u32 b)
{
	return layer_of(mo, k->weapon, k->armed, b) != NULL;
}

/* the extra motion of the 3 letters name, or -1 */
static int face_motion(const char *name)
{
	return gear_named(name);
}

/*
 * A character's mouth and eyelids: the mouth moves when it talks, and
 * the eyes blink every few seconds. The motions are the race's extra
 * ones, and move only those bones.
 */
static void face_step(struct gchar *c, float dt)
{
	const struct motion *mo;

	if (!c->kind->race || c->seen != NEAR) {
		c->face = 0;
		return;
	}
	c->blink -= dt;
	if (!c->face && (c->mouth > 0 || c->blink <= 0.0f)) {
		int m = face_motion(c->mouth > 0 ? "mou" : "eye");

		if (c->mouth > 0) {
			--c->mouth;
		} else {
			u32 r = (g_tick * 2654435761u ^ c->id) >> 20 & 255;

			c->blink = 2.0f + (float)r / 64.0f;
		}
		if (m >= 0) {
			c->face = m + 1;
			c->face_time = 0.0f;
			c->face_wait = 0;
		}
	}
	if (!c->face)
		return;
	mo = motion_of(c->kind, c->face - 1);
	if (!mo) {
		/* not read yet, or the race has none */
		if (++c->face_wait > WANT_FRAMES)
			c->face = 0;
		return;
	}
	c->face_time += dt * mo->speed * TICKS;
	if (c->face_time >= (float)mo->frames)
		c->face = 0;
}

void gear_talk(u32 id, int cycles)
{
	for (int i = 0; i < CHARS; ++i)
		if (g_char[i].used && g_char[i].id == id)
			g_char[i].mouth = cycles;
}

static void pose(struct gchar *c, int blend)
{
	const struct race *r = c->kind->r;
	int m = c->once ? c->once - 1 : c->motion;
	const struct motion *mo = motion_of(c->kind, m);
	const struct motion *was =
		c->fade > 0.0f ? motion_of(c->kind, c->from) : NULL;
	const struct motion *face = c->face ? motion_of(c->kind, c->face - 1) :
					      NULL;
	u32 nb = r->nbones, f0, f1, g = 0;
	float a, ease = 0.0f, l[12];
	C3D_FVec root[3];

	/*
	 * A motion's frames can be missing: freed while the heap was short,
	 * or not made for lack of it. bone_at() would then give the skeleton's
	 * rest pose. Make them again, or keep the last pose.
	 */
	if (mo && m < GEAR_MOTIONS && !frames_of(c->kind, m))
		mo = NULL;
	if (was && c->from < GEAR_MOTIONS && !frames_of(c->kind, c->from))
		was = NULL;
	if (!mo)
		return;
	f0 = (u32)c->time;
	f1 = (f0 + 1) % mo->frames;
	a = c->time - (float)f0;
	if (!blend && a >= 0.5f)
		f0 = f1;
	/* the motion eased out of holds its frame, weighed by a smoothstep */
	if (was) {
		g = (u32)c->from_time < was->frames ? (u32)c->from_time :
						      was->frames - 1;
		ease = c->fade * c->fade * (3.0f - 2.0f * c->fade);
	}
	for (int i = 0; i < 3; ++i)
		root[i] = FVec4_New(c->root[i], c->root[4 + i], c->root[8 + i],
				    c->root[12 + i]);
	for (u32 k = 0; k < nb; ++k) {
		const C3D_FVec *p = k ? c->rows + 3 * r->parents[k] : root;
		float b0[10], b1[10], now[10], then[10];
		const float *f = bone_at(c->kind, m, mo, f0, k, b0);

		if (blend) {
			mix(now, f, bone_at(c->kind, m, mo, f1, k, b1), a);
			f = now;
		}
		if (was) {
			mix(then, f, bone_at(c->kind, c->from, was, g, k, b1),
			    ease);
			f = then;
		}
		if (face && moves(c->kind, face, k)) {
			u32 ff = (u32)c->face_time;

			f = bone_at(c->kind, c->face - 1, face,
				    ff < face->frames ? ff : face->frames - 1,
				    k, b0);
		}
		local_of(l, f);
		for (int i = 0; i < 3; ++i)
			c->rows[3 * k + i] = FVec4_New(
				p[i].x * l[0] + p[i].y * l[4] + p[i].z * l[8],
				p[i].x * l[1] + p[i].y * l[5] + p[i].z * l[9],
				p[i].x * l[2] + p[i].y * l[6] + p[i].z * l[10],
				p[i].x * l[3] + p[i].y * l[7] + p[i].z * l[11] +
					p[i].w);
	}
}

/* where characters stop being drawn */
static float cut(void)
{
	return fmaxf(GEAR_ALWAYS, g_far * g_reach);
}

float gear_cut(void)
{
	return cut();
}

/* 1 when both points, in clip space, are off the same side of the view */
static int beside(const C3D_FVec *a, const C3D_FVec *b)
{
	float ea = a->w + REACH, eb = b->w + REACH;

	return (a->w <= -REACH && b->w <= -REACH) ||
	       (a->x >= ea && b->x >= eb) || (-a->x >= ea && -b->x >= eb) ||
	       (a->y >= ea && b->y >= eb) || (-a->y >= ea && -b->y >= eb);
}

/*
 * Feet and head are both looked at: a cutscene's close-up is narrow, and
 * has the feet far below the picture.
 */
static int in_view(const C3D_Mtx *pv, const struct gchar *c, float *w)
{
	C3D_FVec p = Mtx_MultiplyFVec4(pv, FVec4_New(c->root[12], c->root[13],
						     c->root[14], 1.0f));
	/* the game's y points down */
	C3D_FVec head = Mtx_MultiplyFVec4(
		pv, FVec4_New(c->root[12], c->root[13] - TALL * c->big,
			      c->root[14], 1.0f));

	*w = p.w;
	if (p.w >= cut() || beside(&p, &head))
		return OUT;
	if (p.w <= AFAR * g_detail * c->big)
		return NEAR;
	return p.w > AFARTHER * g_detail * c->big ? NEAR + 2 : NEAR + 1;
}

/* 1 for a body, else how many times past LOD_SIZE its pieces reach */
static float size_of(struct kind *k)
{
	float most = 0.0f, big;

	for (int s = 0; s < SLOTS; ++s)
		if (k->piece[s])
			most = fmaxf(most, k->piece[s]->size);
	big = fmaxf(1.0f, most * k->scale / LOD_SIZE);
	if (big > 1.0f && !k->big_logged) {
		log_line("model %d: reaches %.1f, detailed %.1f times as far\n",
			 k->model, most, big);
		k->big_logged = 1;
	}
	return big;
}

void gear_reach(float scale, float far, float lens)
{
	g_reach = scale;
	g_far = far;
	g_detail = scale / fminf(1.0f, lens);
}

void gear_self(u32 id)
{
	g_self = id;
}

/*
 * the characters past the nearest MAX_DRAWN in view are left out, and
 * those past the nearest FULL_MOST drawn as farther ones
 */
static void keep_nearest(void)
{
	static float w[CHARS];
	u32 n = 0;

	for (int i = 0; i < CHARS; ++i)
		if (g_char[i].used && g_char[i].seen != OUT)
			w[n++] = g_char[i].depth;
	if (n <= FULL_MOST)
		return;
	qsort(w, n, sizeof(*w), by_depth);
	for (int i = 0; i < CHARS; ++i) {
		struct gchar *c = &g_char[i];

		if (!c->used || c->seen == OUT)
			continue;
		if (n > MAX_DRAWN && c->depth > w[MAX_DRAWN - 1])
			c->seen = OUT;
		else if (c->seen == NEAR && c->big == 1.0f &&
			 c->depth > w[FULL_MOST - 1])
			c->seen = NEAR + 1;
	}
}

/*
 * motions held at their first frame, not played: casting, which the PC
 * client holds steady from where its start (GEAR_CAST_START) leaves off
 */
static const u8 g_held[GEAR_MOTIONS] = {
	[GEAR_CAST] = 1,
};

/* gear_light()'s: g_shaded is 0 for the textures as they are */
static int g_shaded;
static C3D_FVec g_light_to, g_light_colour;
static GPU_TEVSCALE g_light_scale;

void gear_light(const float at[3], float strength, const float colour[3])
{
	float len, most, scale;

	g_shaded = at != NULL;
	g_light_to = FVec4_New(0.0f, 0.0f, 0.0f, 0.0f);
	g_light_colour = FVec4_New(1.0f, 1.0f, 1.0f, 1.0f);
	g_light_scale = GPU_TEVSCALE_1;
	if (!at)
		return;
	len = sqrtf(at[0] * at[0] + at[1] * at[1] + at[2] * at[2]);
	len = len > 0.0f ? strength / len : 0.0f;
	g_light_to = FVec4_New(at[0] * len, at[1] * len, at[2] * len, 0.0f);
	/* a vertex's colour stops at 1, so the combiner scales it up */
	most = fmaxf(colour[0], fmaxf(colour[1], colour[2]));
	most *= 1.0f + strength;
	scale = most > 2.0f ? 4.0f : most > 1.0f ? 2.0f : 1.0f;
	g_light_scale = most > 2.0f ? GPU_TEVSCALE_4 :
			most > 1.0f ? GPU_TEVSCALE_2 :
				      GPU_TEVSCALE_1;
	g_light_colour = FVec4_New(colour[0] / scale, colour[1] / scale,
				   colour[2] / scale, 1.0f);
}

/* each bone's place with the skeleton at rest, 3 rows of 4 */
static void rest_rows(const struct race *r, float *out)
{
	for (u32 k = 0; k < r->nbones; ++k) {
		const float *p = out + 12 * r->parents[k];
		float *o = out + 12 * k, l[12];

		local_of(l, r->rest + 10 * k);
		if (!k) {
			memcpy(o, l, sizeof(l));
			continue;
		}
		for (int i = 0; i < 12; ++i) {
			const float *row = p + (i & ~3);

			o[i] = row[0] * l[i & 3] + row[1] * l[4 + (i & 3)] +
			       row[2] * l[8 + (i & 3)] +
			       ((i & 3) == 3 ? row[3] : 0.0f);
		}
	}
}

/* asks for a piece's normals: 0 with no memory for it */
static int ask_normals(struct piece *p, const struct race *r)
{
	u32 n = p->count[0] + p->count[1] + p->count[2];
	u32 ngroups = 0, nwhole = 0, nruns = 0;
	struct normal_group *group = malloc((n + 1) * sizeof(*group));
	struct normal_run *run = malloc((p->count[0] + 1) * sizeof(*run));
	float *rest = malloc(12 * r->nbones * sizeof(*rest));

	if (!group || !run || !rest) {
		free(group);
		free(run);
		free(rest);
		return 0;
	}
	for (u32 i = 0; i < n; ++i) {
		const struct gear_batch *b = &p->batch[i];

		if (!(b->flags & SAME_GROUP)) {
			struct normal_group *g = &group[ngroups++];

			g->verts = (u8 *)p->geo + b->voff;
			g->nverts = b->verts;
			g->slots = p->geo + b->soff;
		}
		if (i >= p->count[0] || !ngroups)
			continue;
		nwhole = ngroups;
		run[nruns].index = (const u16 *)(p->geo + b->ioff);
		run[nruns].count = b->indices;
		run[nruns++].group = ngroups - 1;
	}
	rest_rows(r, rest);
	g_job.piece = p;
	g_job.group = group;
	g_job.run = run;
	g_job.rest = rest;
	g_job.ngroups = ngroups;
	g_job.nwhole = nwhole;
	g_job.nruns = nruns;
	g_job.nbones = r->nbones;
	__atomic_store_n(&g_job.state, JOB_ASKED, __ATOMIC_RELEASE);
	if (g_battle_reader)
		LightEvent_Signal(&g_battle_event);
	else
		do_normals();
	return 1;
}

/*
 * The normals of one piece in view that has none, the nearest
 * character's first, asked for once the last one is done. Until then a
 * piece is lit the same all over.
 */
static void next_normals(void)
{
	struct piece *next = NULL;
	const struct gchar *of = NULL;

	if (!end_normals() || !g_shaded)
		return;
	for (int i = 0; i < CHARS; ++i) {
		const struct gchar *c = &g_char[i];

		if (!c->used || c->seen == OUT || (of && c->depth >= of->depth))
			continue;
		for (int s = 0; s < SLOTS; ++s) {
			struct piece *p = c->kind->piece[s];

			if (!p || p->normals == NORMALS_DONE ||
			    p->normals > g_tick)
				continue;
			next = p;
			of = c;
			break;
		}
	}
	if (next && !ask_normals(next, of->kind->r))
		next->normals = g_tick + NORMALS_RETRY;
}

void gear_pose(const C3D_Mtx *proj, const C3D_Mtx *view, float dt)
{
	C3D_Mtx pv;

	if (!g_open)
		return;
	Mtx_Multiply(&pv, proj, view);
	++g_tick;
	for (int i = 0; i < CHARS; ++i) {
		struct gchar *c = &g_char[i];
		const struct motion *mo;
		float t;

		if (!c->used)
			continue;
		if (c->wanted) {
			if (motion_of(c->kind, c->wanted - 1))
				start_once(c, c->wanted - 1);
			else if (g_tick > c->wait_until)
				c->wanted = 0;
		}
		mo = motion_of(c->kind, c->once ? c->once - 1 : c->motion);
		if (!mo) {
			/* an extra motion let go: the idle again */
			c->once = 0;
			c->motion = GEAR_IDLE;
			c->time = 0.0f;
			mo = motion_of(c->kind, GEAR_IDLE);
		}
		c->was = c->seen;
		if (c->fade > 0.0f)
			c->fade = fmaxf(0.0f, c->fade - dt / c->fade_for);
		t = c->time + dt * mo->speed * c->rate * TICKS;
		if (!c->once || t < (float)(mo->frames - 1))
			c->hold_until = g_tick + HOLD_FRAMES;
		/*
		 * a motion played once gives way to the other at its end, or
		 * stays on its last frame a while for the one asked for, still
		 * read (fishing's cast, before the wait)
		 */
		if (c->once && t >= (float)(mo->frames - 1) &&
		    c->asked >= GEAR_MOTIONS && c->asked != c->motion &&
		    g_tick < c->hold_until) {
			c->time = (float)(mo->frames - 1);
		} else if (c->once && t >= (float)(mo->frames - 1)) {
			ease_out(c);
			c->once = 0;
			c->time = 0.0f;
		} else if (!c->once && c->motion < GEAR_MOTIONS &&
			   g_held[c->motion]) {
			c->time = 0.0f;
		} else if (!c->once && c->to_end) {
			c->time = fminf(t, (float)(mo->frames - 1));
		} else {
			c->time = fmodf(t, (float)mo->frames);
		}
		c->big = size_of(c->kind);
		face_step(c, dt);
		c->seen = c->hidden ? OUT : in_view(&pv, c, &c->depth);
	}
	keep_nearest();
	g_posed = 0;
	for (int i = 0; i < CHARS; ++i) {
		struct gchar *c = &g_char[i];
		/*
		 * far away: every second frame, past AFARTHER every fourth,
		 * so each frame poses a share of them
		 */
		u32 every = c->seen > NEAR + 1 ? 3 : 1;

		if (!c->used || c->seen == OUT)
			continue;
		if (c->seen > NEAR && c->was != OUT && c->posed &&
		    c->id != g_self && (i + g_tick) & every)
			continue;
		pose(c, c->seen == NEAR);
		c->posed = 1;
		++g_posed;
	}
	next_normals();
}

u32 gear_posed(void)
{
	return g_posed;
}

static int g_textured = -1;
static const C3D_Tex *g_bound;

static void set_combiner(int textured)
{
	C3D_TexEnv *env;

	if (textured == g_textured)
		return;
	g_textured = textured;
	env = C3D_GetTexEnv(0);
	C3D_TexEnvInit(env);
	C3D_TexEnvSrc(env, C3D_Both,
		      textured ? GPU_TEXTURE0 : GPU_PRIMARY_COLOR, 0, 0);
	C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
	if (!g_shaded)
		return;
	if (textured) {
		C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
		C3D_TexEnvFunc(env, C3D_RGB, GPU_MODULATE);
	}
	C3D_TexEnvScale(env, C3D_RGB, g_light_scale);
}

/* a group's bones and vertices, before the first of its batches drawn */
static void bind_group(const struct gchar *c, const struct piece *p,
		       const struct gear_batch *b)
{
	const u8 *slot = p->geo + b->soff;
	u32 nb = c->kind->r->nbones;
	C3D_FVec *u =
		C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, g_u_bones, 3 * b->slots);
	C3D_BufInfo *buf = C3D_GetBufInfo();

	for (u32 i = 0; i < b->slots; ++i)
		memcpy(u + 3 * i, c->rows + 3 * (slot[i] < nb ? slot[i] : 0),
		       3 * sizeof(*u));
	BufInfo_Init(buf);
	BufInfo_Add(buf, p->geo + b->voff, VERTEX, 4, 0x3210);
}

static void draw_piece(const struct gchar *c, struct piece *p, int version,
		       u32 *draws, u32 *tris)
{
	const struct gear_batch *b = p->batch, *leader = NULL;
	int bound = 0;

	p->drawn = g_tick;

	for (int v = 0; v < version; ++v)
		b += p->count[v];
	for (u32 i = 0; i < p->count[version]; ++i, ++b) {
		u16 t = b->tex < PIECE_TEXTURES ? p->tex[b->tex] : 0;
		C3D_Tex *tex = t ? g_tex[t - 1].tex : NULL;

		if (!(b->flags & SAME_GROUP)) {
			leader = b;
			bound = 0;
		}
		if ((c->kind->hidden >> b->cls) & 1 || !leader)
			continue;
		if (!bound) {
			bind_group(c, p, leader);
			bound = 1;
		}
		if (tex && g_bound != tex) {
			g_bound = tex;
			C3D_TexBind(0, tex);
		}
		set_combiner(tex != NULL);
		C3D_DrawElements(GPU_TRIANGLES, b->indices, C3D_UNSIGNED_SHORT,
				 p->geo + b->ioff);
		*tris += b->indices / 3;
		++*draws;
	}
}

/*
 * A character past FADE_FROM of the cut fades out to it, so it does not
 * pop in and out at the edge. The GPU's fog can't do this: it blends to
 * the fog's colour, which shows as a flat shape wherever the ground
 * behind is clearer than the characters' cut.
 */
#define FADE_FROM 0.8f

/* how opaque a character is drawn, 0 to 255 */
static u32 opacity(const struct gchar *c)
{
	float far = cut(), from = FADE_FROM * far;

	if (c->depth <= from)
		return 255;
	return (u32)(255.0f * fmaxf(0.0f, (far - c->depth) / (far - from)));
}

/* the combiner's stage 2: the alpha times a (255 drawn as it is) */
static void fade_to(u32 a)
{
	C3D_TexEnv *env = C3D_GetTexEnv(2);

	C3D_TexEnvInit(env);
	if (a < 255) {
		C3D_TexEnvSrc(env, C3D_Alpha, GPU_PREVIOUS, GPU_CONSTANT, 0);
		C3D_TexEnvFunc(env, C3D_Alpha, GPU_MODULATE);
		C3D_TexEnvColor(env, a << 24);
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA,
			       GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA,
			       GPU_ONE_MINUS_SRC_ALPHA);
	} else {
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO,
			       GPU_ONE, GPU_ZERO);
	}
}

static void begin_draw(const C3D_Mtx *proj, const C3D_Mtx *view)
{
	C3D_AttrInfo *a;

	C3D_BindProgram(&g_prog);
	a = C3D_GetAttrInfo();
	AttrInfo_Init(a);
	AttrInfo_AddLoader(a, 0, GPU_FLOAT, 4);
	AttrInfo_AddLoader(a, 1, GPU_FLOAT, 4);
	AttrInfo_AddLoader(a, 2, GPU_FLOAT, 2);
	AttrInfo_AddLoader(a, 3, GPU_UNSIGNED_BYTE, 4);
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_proj, proj);
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_view, view);
	*C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, g_u_light, 1) = g_light_to;
	*C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, g_u_colour, 1) = g_light_colour;
	C3D_AlphaTest(true, GPU_GREATER, 0x45);
	g_textured = -1;
	g_bound = NULL;
}

/* 1 when gear_draw() draws it */
static int drawn(const struct gchar *c)
{
	return c->used && c->seen != OUT && c->posed;
}

u32 gear_drawn(struct gear_drawn *out, u32 most, float far)
{
	u32 n = 0;

	for (int i = 0; i < CHARS && n < most; ++i) {
		const struct gchar *c = &g_char[i];

		if (!drawn(c) || c->hidden || c->depth >= far)
			continue;
		out[n].id = c->id;
		memcpy(out[n].at, c->root + 12, sizeof(out[n].at));
		out[n].depth = c->depth;
		out[n++].opaque = (float)opacity(c) / 255.0f;
	}
	return n;
}

void gear_draw_flat(const C3D_Mtx *proj, const C3D_Mtx *view,
		    const struct gear_flat *who, u32 n, float dark, u32 *draws,
		    u32 *tris)
{
	if (!g_open)
		return;
	begin_draw(proj, view);
	/* the texture's alpha is only tested: the darkness is the constant's */
	C3D_BlendingColor((u32)(255.0f * dark) << 24);
	C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ZERO,
		       GPU_ONE_MINUS_CONSTANT_ALPHA, GPU_ZERO, GPU_ONE);
	C3D_StencilTest(true, GPU_EQUAL, 0, 0xFF, 0xFF);
	C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_INCR);
	for (u32 k = 0; k < n; ++k) {
		const struct gchar *c = NULL;
		C3D_Mtx flat;

		for (int i = 0; i < CHARS && !c; ++i)
			if (g_char[i].id == who[k].id && drawn(&g_char[i]))
				c = &g_char[i];
		if (!c)
			continue;
		Mtx_Multiply(&flat, view, &who[k].to_ground);
		C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_u_view, &flat);
		for (int s = 0; s < SLOTS; ++s)
			if (c->kind->piece[s])
				draw_piece(c, c->kind->piece[s], 2, draws,
					   tris);
	}
	C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0);
	C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_KEEP);
	fade_to(255);
}

void gear_draw(const C3D_Mtx *proj, const C3D_Mtx *view, u32 *draws, u32 *tris)
{
	u32 fade = 255;

	if (!g_open)
		return;
	begin_draw(proj, view);
	for (int i = 0; i < CHARS; ++i) {
		const struct gchar *c = &g_char[i];

		if (!drawn(c))
			continue;
		if (opacity(c) != fade) {
			fade = opacity(c);
			fade_to(fade);
		}
		{
			/* the casting glow: light added after the texture */
			C3D_TexEnv *env = C3D_GetTexEnv(1);

			C3D_TexEnvInit(env);
			if (c->tint) {
				C3D_TexEnvSrc(env, C3D_RGB, GPU_PREVIOUS,
					      GPU_CONSTANT, 0);
				C3D_TexEnvFunc(env, C3D_RGB, GPU_ADD);
				C3D_TexEnvColor(env, c->tint);
			}
		}
		for (int s = 0; s < SLOTS; ++s)
			if (c->kind->piece[s])
				draw_piece(c, c->kind->piece[s], c->seen - NEAR,
					   draws, tris);
	}
	C3D_TexEnvInit(C3D_GetTexEnv(1));
	if (fade != 255)
		fade_to(255);
}

void gear_stop(void)
{
	if (!g_battle_reader)
		return;
	__atomic_store_n(&g_battle_quit, 1, __ATOMIC_RELEASE);
	LightEvent_Signal(&g_battle_event);
	threadJoin(g_battle_reader, U64_MAX);
	threadFree(g_battle_reader);
	g_battle_reader = NULL;
}

u32 gear_models(void)
{
	return g_nmodels;
}

/*
 * The game's stand-in models, a few triangles and an 8 by 8 texture, are
 * under STAND_IN_BYTES in model.pak. The switches and "???" spots that
 * use them are there to be talked to, and the game shows no body.
 */
#define STAND_IN_BYTES 2048

int gear_model_shown(u32 number)
{
	const u32 *e = g_mpak ? find(g_mindex, g_nmodels, number) : NULL;

	return !e || e[2] >= STAND_IN_BYTES;
}
