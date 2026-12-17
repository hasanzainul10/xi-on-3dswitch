/* SPDX-License-Identifier: MIT */
/*
 * Cutscenes and actors (cutscene.h). The camera and the marks are the 3DS
 * client's (3ds/zone_main.c).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/event.h"
#include "../../3ds/walk.h"
#include "cutscene.h"
#include "data.h"
#include "map.h"
#include "map3d.h"
#include "page.h"
#include "sound.h"

#define TICKS 60.0f
/* a file's sizes: a camera key, a fade and a sound, in bytes */
#define KEY_BYTES 32
#define FADE_BYTES 8
#define SOUND_BYTES 8
/* a key's floats: eye, look point, when (0 to 1) and focal length */
#define KF 8

/* the file of the schedule whose camera plays, and its paths */
static uint8_t *file_data;
static const uint8_t *paths;
static uint32_t npaths, path_ticks;
static float path_time;
static char path_name[4];

#define FADES 8
static struct {
	float start, ticks;
	uint8_t to;
} fades[FADES];
static int nfades;
#define SOUNDS 16
static struct {
	float start;
	uint32_t number;
} sounds[SOUNDS];
static int nsounds;
/* ticks since the fades' and sounds' schedule began */
static float clock_ticks;
/* a brightness, 128 as the picture is: the fade under way and its end */
static float fade_from = 128, fade_end = 128, fade_len, fade_gone,
	     fade_now = 128;

#define MARKED 16
static struct mark {
	int i;
	uint32_t id;
	float pos[3], yaw, was[3], was_yaw;
	int turns;
} marked[MARKED];
static int nmarked;
static bool self_marked, self_turns;
static float self_at[3], self_yaw, self_was[3], self_was_yaw;
/* the server's counts of zones and moves when our mark began */
static uint32_t self_changes, self_moves;

#define HIDDEN 16
static uint32_t hidden[HIDDEN], shown[HIDDEN];
static int nhidden, nshown;
static bool running;
/* the running event has moved the camera, so it is a scene, not a talk */
static bool filmed;

static int find_mark(uint32_t id);

static int find(const uint32_t *list, int n, uint32_t id)
{
	int k;

	for (k = 0; k < n; k++)
		if (list[k] == id)
			return k;
	return -1;
}

/*
 * The zone whose map a scene is shown in, 0 for ours. Our own actors are
 * not in that place, so only those the script puts on marks show.
 */
static int scene_zone;
/* the area whose map is not on the card, so it is not asked for again */
static int scene_missing = -1;
bool cutscene_hides(uint32_t id)
{
	if (scene_zone && find_mark(id) < 0)
		return true;
	return find(hidden, nhidden, id) >= 0;
}

bool cutscene_shows(uint32_t id)
{
	return find(shown, nshown, id) >= 0;
}

bool cutscene_running(void)
{
	return running;
}

bool cutscene_filmed(void)
{
	return running && (filmed || scene_zone);
}

static void camera_done(void)
{
	paths = NULL;
	free(file_data);
	file_data = NULL;
	map3d_cut(NULL, NULL, 0);
}

void cutscene_reset(void)
{
	camera_done();
	nfades = nsounds = nmarked = nhidden = nshown = 0;
	self_marked = running = filmed = false;
	scene_zone = 0;
	scene_missing = -1;
	fade_from = fade_end = fade_now = 128;
	fade_len = 0;
}

static uint16_t u16_at(const uint8_t *p)
{
	return p[0] | p[1] << 8;
}

static uint32_t u32_at(const uint8_t *p)
{
	return u16_at(p) | (uint32_t)u16_at(p + 2) << 16;
}

static float float_at(const uint8_t *p)
{
	float f;

	memcpy(&f, p, sizeof(f));
	return f;
}

static uint8_t *read_cuts(int n, long *size)
{
	char path[64];
	uint8_t *data = NULL;
	FILE *f;

	snprintf(path, sizeof(path), "%s/zones/cut%d.bin", data_dir(), n);
	f = fopen(path, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	*size = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (*size >= 12)
		data = malloc(*size);
	if (data && (fread(data, 1, *size, f) != (size_t)*size ||
		     memcmp(data, "XC3T0004", 8))) {
		free(data);
		data = NULL;
	}
	fclose(f);
	return data;
}

static void take_fades(const uint8_t *p, uint32_t n)
{
	uint32_t k;

	for (k = 0; k < n && k < FADES; k++, p += FADE_BYTES) {
		fades[k].start = u16_at(p);
		fades[k].ticks = u16_at(p + 2);
		/* the colours are greys: one channel tells */
		fades[k].to = p[4];
	}
	nfades = k;
}

static void take_sounds(const uint8_t *p, uint32_t n)
{
	uint32_t k;

	for (k = 0; k < n && k < SOUNDS; k++, p += SOUND_BYTES) {
		sounds[k].start = u16_at(p);
		sounds[k].number = u32_at(p + 4);
	}
	nsounds = k;
}

/*
 * Starts schedule name of file n. One without a camera's path, or that
 * cannot be read, is over at once.
 */
static void start(int n, const char name[4])
{
	long size = 0, at = 12;
	uint8_t *data = read_cuts(n, &size);
	uint32_t left = data ? u32_at(data + 8) : 0;

	for (; left && at + 16 <= size; left--) {
		uint32_t np = u32_at(data + at + 4);
		uint32_t nf = u32_at(data + at + 8);
		uint32_t ns = u32_at(data + at + 12);
		long first = at + 16, end = first;
		uint32_t k, ticks = 0;

		for (k = 0; k < np && end + 4 <= size; k++) {
			ticks += u16_at(data + end);
			end += 4 + KEY_BYTES * u16_at(data + end + 2);
		}
		if (end + FADE_BYTES * (long)nf + SOUND_BYTES * (long)ns > size)
			break;
		if (memcmp(data + at, name, 4)) {
			at = end + FADE_BYTES * nf + SOUND_BYTES * ns;
			continue;
		}
		log_line("cutscene %d %.4s: %lu paths, %lu fades, %lu sounds\n",
			 n, name, (unsigned long)np, (unsigned long)nf,
			 (unsigned long)ns);
		/*
		 * A camera path has no fades: the event starts it right
		 * after a fade, so the fade that waits stays.
		 */
		if (nf || ns) {
			if (!nfades && !nsounds)
				clock_ticks = 0;
			if (nf)
				take_fades(data + end, nf);
			if (ns)
				take_sounds(data + end + FADE_BYTES * nf, ns);
		}
		/* a schedule of fades alone leaves the camera's playing */
		if (!np)
			break;
		camera_done();
		file_data = data;
		paths = data + first;
		npaths = np;
		filmed = true;
		path_ticks = ticks;
		path_time = 0;
		memcpy(path_name, name, 4);
		return;
	}
	free(data);
	ev_cut_done(name);
}

static float catmull(float p0, float p1, float p2, float p3, float t)
{
	return 0.5f * (2 * p1 + (p2 - p0) * t +
		       (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t +
		       (3 * p1 - p0 - 3 * p2 + p3) * t * t * t);
}

/* Places the camera where the paths have it now. */
static void camera(float dt)
{
	const uint8_t *p = paths;
	float t, u, w, t0, t1, eye[3], look[3], f0, f1;
	uint32_t k, ticks = 0, keys = 0;
	int i = 0, a, b, d, c;

	if (!p)
		return;
	path_time += dt * TICKS;
	t = path_time;
	if (t > path_ticks)
		ev_cut_done(path_name);
	/* the path now, whose end holds when it is the last */
	for (k = 0; k < npaths; k++) {
		ticks = u16_at(p);
		keys = u16_at(p + 2);
		if (t <= ticks || k + 1 == npaths)
			break;
		t -= ticks;
		p += 4 + KEY_BYTES * keys;
	}
	if (!keys)
		return;
	p += 4;
	u = ticks && t < ticks ? t / ticks : 1.0f;
#define KEY(key, field) float_at(p + 4 * (KF * (key) + (field)))
	while (i + 2 < (int)keys && KEY(i + 1, 6) <= u)
		i++;
	a = i ? i - 1 : i;
	b = i + 1 < (int)keys ? i + 1 : i;
	d = b + 1 < (int)keys ? b + 1 : b;
	t0 = KEY(i, 6);
	t1 = KEY(b, 6);
	w = t1 > t0 ? (u - t0) / (t1 - t0) : 0.0f;
	w = w < 0 ? 0 : w > 1 ? 1 : w;
	for (c = 0; c < 6; c++) {
		float v =
			catmull(KEY(a, c), KEY(i, c), KEY(b, c), KEY(d, c), w);

		if (c < 3)
			eye[c] = v;
		else
			look[c - 3] = v;
	}
	/* the focal length goes straight from key to key */
	f0 = KEY(i, 7);
	f1 = KEY(b, 7);
#undef KEY
	map3d_cut(eye, look, f0 + (f1 - f0) * w);
}

/* a fade from the picture as it is now to the grey to, over ticks */
static void fade_to(float to, float ticks, float gone)
{
	fade_from = fade_now;
	fade_end = to;
	fade_len = ticks > 1 ? ticks : 1;
	fade_gone = gone;
}

/*
 * The sounds and fades that are due, and the fade under way stepped. A
 * picture left faded when the event is over comes back.
 */
static void fade_step(float dt)
{
	float part;
	int k;

	clock_ticks += dt * TICKS;
	for (k = 0; k < nsounds;) {
		if (sounds[k].start > clock_ticks) {
			k++;
			continue;
		}
		sound_play(sounds[k].number);
		sounds[k] = sounds[--nsounds];
	}
	for (k = 0; k < nfades;) {
		if (fades[k].start > clock_ticks) {
			k++;
			continue;
		}
		fade_to(fades[k].to, fades[k].ticks,
			clock_ticks - fades[k].start);
		fades[k] = fades[--nfades];
	}
	if (!running && !nfades && fade_end != 128)
		fade_to(128, 30, 0);
	if (fade_len <= 0)
		return;
	fade_gone += dt * TICKS;
	part = fade_gone < fade_len ? fade_gone / fade_len : 1.0f;
	fade_now = fade_from + (fade_end - fade_from) * part;
	if (part >= 1.0f)
		fade_len = 0;
}

int cutscene_fade(void)
{
	int level = fade_now < 128 ? (int)((fade_now - 128) * 16 / 128) :
				     (int)((fade_now - 128) * 16 / 127);

	return level < -16 ? -16 : level > 16 ? 16 : level;
}

static int entity_of(const struct xi_zone *z, uint32_t id)
{
	int i;

	for (i = 0; i < XI_ENTITIES; i++)
		if (z->entity[i].seen && z->entity[i].id == id)
			return i;
	return -1;
}

/* The mark for actor id, in entity i, taken when it has none yet. */
static struct mark *mark_of(const struct xi_zone *z, uint32_t id, int i)
{
	struct mark *m;
	int k;

	for (k = 0; k < nmarked; k++)
		if (marked[k].id == id)
			return &marked[k];
	if (nmarked == MARKED)
		return NULL;
	m = &marked[nmarked++];
	m->i = i;
	m->id = id;
	memcpy(m->was, z->entity[i].pos, sizeof(m->was));
	m->was_yaw = z->entity[i].yaw;
	return m;
}

/*
 * Actors stay on the marks the script gives while the event runs, as the
 * server's updates would move them back, and then go back. We are moved
 * too, as the PC client moves us.
 */
static int find_mark(uint32_t id)
{
	int k;

	for (k = 0; k < nmarked; k++)
		if (marked[k].id == id)
			return k;
	return -1;
}

/* Puts actor m.who on its mark. Returns false when it is not here yet. */
static bool place(struct xi_zone *z, const struct ev_mark *m)
{
	struct mark *to;
	int i;

	if (m->who == z->login->character) {
		if (!self_marked) {
			self_marked = true;
			memcpy(self_was, z->pos, sizeof(self_was));
			self_was_yaw = z->yaw;
			self_changes = z->changes;
			self_moves = z->moved;
		}
		memcpy(self_at, m->pos, sizeof(self_at));
		self_turns = m->turns;
		self_yaw = m->yaw;
		return true;
	}
	i = entity_of(z, m->who);
	if (i < 0)
		return false;
	to = mark_of(z, m->who, i);
	if (!to)
		return true;
	memcpy(to->pos, m->pos, sizeof(to->pos));
	to->yaw = m->yaw;
	to->turns = m->turns;
	/* put there at once, not walked */
	if (!m->walks)
		walk_reset(i, m->pos[0], m->pos[2]);
	return true;
}

/* Marks of actors the server has not sent yet are kept until it does. */
#define AWAITED 16
static struct ev_mark awaited[AWAITED];
static int nawaited;

static void keep_marks(struct xi_zone *z)
{
	struct ev_mark m;
	int k;

	for (k = 0; k < nawaited;) {
		if (place(z, &awaited[k]))
			awaited[k] = awaited[--nawaited];
		else
			k++;
	}
	while (ev_mark(&m)) {
		if (place(z, &m))
			continue;
		for (k = 0; k < nawaited && awaited[k].who != m.who; k++)
			;
		if (k == AWAITED)
			continue;
		awaited[k] = m;
		if (k == nawaited)
			nawaited++;
	}
	for (k = 0; k < nmarked; k++) {
		struct xi_entity *e = &z->entity[marked[k].i];

		if (e->id != marked[k].id)
			continue;
		memcpy(e->pos, running ? marked[k].pos : marked[k].was,
		       sizeof(e->pos));
		if (!running)
			e->yaw = marked[k].was_yaw;
		else if (marked[k].turns)
			e->yaw = marked[k].yaw;
		if (!running)
			walk_reset(marked[k].i, e->pos[0], e->pos[2]);
	}
	if (self_marked && running) {
		memcpy(z->pos, self_at, sizeof(self_at));
		if (self_turns)
			z->yaw = self_yaw;
	} else if (self_marked) {
		/* not when the server has put us elsewhere since */
		if (z->changes == self_changes && z->moved == self_moves) {
			memcpy(z->pos, self_was, sizeof(self_was));
			z->yaw = self_was_yaw;
		}
		self_marked = false;
	}
	if (!running)
		nmarked = nawaited = 0;
}

static void keep_hides(void)
{
	uint32_t who;
	int hide, k;

	while (ev_hide(&who, &hide)) {
		k = find(hidden, nhidden, who);
		if (hide && k < 0 && nhidden < HIDDEN)
			hidden[nhidden++] = who;
		else if (!hide && k >= 0)
			hidden[k] = hidden[--nhidden];
		k = find(shown, nshown, who);
		if (!hide && k < 0 && nshown < HIDDEN)
			shown[nshown++] = who;
		else if (hide && k >= 0)
			shown[k] = shown[--nshown];
	}
	if (!running)
		nhidden = nshown = 0;
}

static const float *place_of(const struct xi_zone *z, uint32_t id)
{
	int i;

	if (id == z->login->character)
		return z->pos;
	i = entity_of(z, id);
	return i >= 0 ? z->entity[i].pos : NULL;
}

/* the actors the script turns towards another */
static void turns(struct xi_zone *z)
{
	uint32_t who, at;
	float yaw;
	int i;

	while (ev_look(&who, &at, &yaw)) {
		if (at) {
			const float *a = place_of(z, who);
			const float *b = place_of(z, at);

			if (!a || !b)
				continue;
			yaw = atan2f(-(b[2] - a[2]), b[0] - a[0]);
		}
		i = entity_of(z, who);
		if (who == z->login->character)
			z->yaw = yaw;
		else if (i >= 0)
			z->entity[i].yaw = yaw;
	}
}

/*
 * The doors a script opens or shuts stay so while its event runs, then
 * go back to what the server says.
 */
#define EVENT_DOORS 8
static struct {
	uint32_t who;
	uint8_t status, was;
} event_door[EVENT_DOORS];
static int nevent_doors;

static void keep_doors(struct xi_zone *z)
{
	uint32_t who;
	int status;

	while (ev_door(&who, &status)) {
		int i = entity_of(z, who), k;

		for (k = 0; k < nevent_doors && event_door[k].who != who; k++)
			;
		if (i < 0 || k == EVENT_DOORS)
			continue;
		if (k == nevent_doors) {
			nevent_doors++;
			event_door[k].who = who;
			event_door[k].was = z->entity[i].status;
		}
		event_door[k].status = (uint8_t)status;
	}
	for (int k = 0; k < nevent_doors; k++) {
		int i = entity_of(z, event_door[k].who);

		if (i >= 0)
			z->entity[i].status = running ? event_door[k].status :
							event_door[k].was;
	}
	if (!running)
		nevent_doors = 0;
}

/* the zone the script's actors are looked up in, set by cutscene_poll */
static const struct xi_zone *polled;

float ev_actor_speed(uint32_t who)
{
	const struct xi_zone *z = polled;
	int i;

	if (!z)
		return 0.0f;
	if (who == z->login->character)
		return (z->speed ? z->speed : 40) / 10.0f;
	i = entity_of(z, who);
	return i >= 0 ? z->entity[i].speed / 10.0f : 0.0f;
}

int ev_actor_at(uint32_t who, float pos[3], float *yaw)
{
	const struct xi_zone *z = polled;
	int i;

	if (!z)
		return 0;
	if (who == z->login->character) {
		memcpy(pos, z->pos, sizeof(z->pos));
		*yaw = z->yaw;
		return 1;
	}
	i = entity_of(z, who);
	if (i < 0)
		return 0;
	memcpy(pos, z->entity[i].pos, 12);
	*yaw = z->entity[i].yaw;
	/* a scene's mark holds over what the server says */
	for (int k = 0; k < nmarked; k++) {
		if (marked[k].i != i)
			continue;
		memcpy(pos, marked[k].pos, 12);
		if (marked[k].turns)
			*yaw = marked[k].yaw;
	}
	return 1;
}

/*
 * Shows the map of the area a scene is set in, and ours again when it is
 * over. Our collision and NPCs stay, as we are still in our own zone.
 */
static void scene_area(const struct xi_zone *z)
{
	char dir[64], path[80];
	int want = ev_area();
	FILE *f;

	if (want == z->zone || z->in_mog_house)
		want = 0;
	if (!want)
		scene_missing = -1;
	if (want == scene_zone || want == scene_missing)
		return;
	snprintf(dir, sizeof(dir), "%s/maps/%d", data_dir(),
		 want ? want : z->zone);
	snprintf(path, sizeof(path), "%s/mesh.bin", dir);
	f = fopen(path, "rb");
	if (!f) {
		log_line("scene: area %d has no map\n", want);
		scene_missing = want;
		return;
	}
	fclose(f);
	if (map_open(dir)) {
		log_line("scene: area %d map failed\n", want);
		scene_missing = want;
		return;
	}
	map3d_sky(want ? want : z->zone);
	scene_zone = want;
	log_line("scene: area %d shown\n", want);
}

int cutscene_area(void)
{
	return scene_zone;
}

void cutscene_poll(struct xi_zone *z, float dt)
{
	char name[4];
	int n;
	uint32_t who;

	polled = z;

	if (dt > 0.1f)
		dt = 0.1f;
	running = ev_state() != EV_OFF;
	if (!running)
		filmed = false;
	scene_area(z);
	while (ev_cutscene(&n, name))
		start(n, name);
	/* scenes use NPCs the server never sends by itself: ask for them */
	while (ev_cast(&who))
		xi_zone_entity(z, who);
	keep_marks(z);
	keep_hides();
	keep_doors(z);
	turns(z);
	fade_step(dt);
	if (!running && paths)
		camera_done();
	camera(dt);
}
