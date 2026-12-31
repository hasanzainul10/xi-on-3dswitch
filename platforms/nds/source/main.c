// SPDX-License-Identifier: MIT
/*
 * A viewer for one zone: the map, its roofs and its NPCs. The D-pad
 * moves the view (B held moves it faster). The cross in the middle of
 * the screen marks the middle.
 *
 * With a login file (net.h) it plays on the server instead: the view
 * follows our character, the D-pad walks, and the players, NPCs and
 * monsters the server tells of show. Each zone the server moves us to
 * is opened from the data folder (data.h).
 */
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <filesystem.h>
#include <nds.h>

#include "../../3ds/battletext.h"
#include "../../3ds/chatlog.h"
#include "../../3ds/collide.h"
#include "../../3ds/event.h"
#include "../../3ds/names.h"
#include "../../3ds/target.h"
#include "../../3ds/walk.h"
#include "camera.h"
#include "settings.h"
#include "cutscene.h"
#include "data.h"
#include "ask.h"
#include "battle.h"
#include "chat.h"
#include "craft.h"
#include "command.h"
#include "crossbar.h"
#include "death.h"
#include "follow.h"
#include "describe.h"
#include "icons.h"
#include "dialog.h"
#include "doors.h"
#include "entities.h"
#include "fishing.h"
#include "gear.h"
#include "group.h"
#include "heapguard.h"
#include "house.h"
#include "hud.h"
#include "irq.h"
#include "lines.h"
#include "loading.h"
#include "macro.h"
#include "map.h"
#include "map3d.h"
#include "mapview.h"
#include "move.h"
#include "lid.h"
#include "net.h"
#include "signin.h"
#include "fx.h"
#include "gallery.h"
#include "menu.h"
#include "music.h"
#include "sound.h"
#include "nametag.h"
#include "npc.h"
#include "page.h"
#include "party.h"
#include "photo.h"
#include "radar.h"
#include "records.h"
#include "shop.h"
#include "ships.h"
#include "ui_tabs.h"
#include "weather.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

/* the zone the viewer shows offline, and its music */
#define OFFLINE_ZONE 235
/*
 * the character it walks: a Hume, at the server's usual speed, a few
 * yalms east of Brunhilde, with an id no NPC has
 */
#define OFFLINE_RACE 1
#define OFFLINE_SPEED 40
#define OFFLINE_ASIDE 2.0f
#define OFFLINE_SELF 0x7FFFFFF0u
#define OFFLINE_MUSIC 152
/*
 * how fast Y with the D-pad turns and tilts the camera, degrees a
 * second, and with L or R brings it nearer (1/16 yalm a second)
 */
#define TURN_RATE 120.0f
#define TILT_RATE 60.0f
#define ZOOM_RATE 96.0f
/* how fast the camera swings behind a walking character, degrees a second */
#define FOLLOW_RATE 90.0f
/* the zoom (256 for 1) in a room of the 2D map: 512 is twice as close */
#define INDOOR_ZOOM 256
/* Brunhilde, in Bastok Markets, in 1/256 yalm */
static const int32_t start[3] = { -305775 * 256 / 1000, -10319 * 256 / 1000,
				  -152173 * 256 / 1000 };

static void setup_video(void)
{
	videoSetMode(MODE_5_2D);
	vramSetPrimaryBanks(VRAM_A_MAIN_BG_0x06000000,
			    VRAM_B_MAIN_BG_0x06020000,
			    VRAM_C_MAIN_BG_0x06040000,
			    VRAM_D_MAIN_BG_0x06060000);
	vramSetBankE(VRAM_E_MAIN_SPRITE);
	vramSetBankF(VRAM_F_SPRITE_EXT_PALETTE);
	videoSetModeSub(MODE_0_2D);
	vramSetBankH(VRAM_H_SUB_BG);
	vramSetBankI(VRAM_I_SUB_BG_0x06208000);
	page_init();
}

/*
 * The step the main loop is in, and how many times it has gone round:
 * if it stops for 3 seconds, the vertical blank's interrupt says where
 */
static volatile int step;
/* the part of a step being run, to name where the game stopped */
static volatile int sub;
static volatile uint32_t loops;
/* the sign-in page waits on the player, which is no stop */
static volatile bool signing_in;
/* the main loop's steps, in the order it takes them */
enum {
	STEP_NONE,
	STEP_INPUT,
	STEP_NET,
	STEP_ZONE,
	STEP_WALK,
	STEP_EVENTS,
	STEP_EYE,
	STEP_CHARS,
	STEP_CAMERA,
	STEP_TURN,
	STEP_VIEW,
	STEP_DOORS,
	STEP_NPC,
	STEP_FX,
	STEP_MAP,
	STEP_HUD,
	STEP_TAB,
	STEP_LOAD,
	STEP_IDLE, /* waiting for the vertical blank */
	STEP_VBLANK,
	STEP_MUSIC,
	STEP_SOUND,
	STEPS
};
static const char *const step_name[STEPS] = {
	"",	 "input", "net",  "zone", "walk",  "events", "eye",
	"chars", "cam",	  "turn", "view", "doors", "npc",    "fx",
	"map",	 "hud",	  "tab",  "load", "idle",  "vblank", "music", "sound",
};
/*
 * The system counter's ticks each step took, summed, and its longest
 * once, for the log: a stutter is a long frame that a sum hides.
 */
static uint32_t step_ticks[STEPS], step_most[STEPS], steps_frames;
static uint64_t step_at;
/* a frame's time, in us */
#define FRAME_US 16715
/* frames longer than LONG_MS, and the longest, since the last log */
#define LONG_MS 20
static uint32_t long_frames, frame_most;

/* the step begun: the last one's time added to its sum */
static void step_to(int next)
{
	uint64_t now = systemCounterGetTicks();
	uint32_t took = (uint32_t)(now - step_at);

	step_ticks[step] += took;
	if (took > step_most[step])
		step_most[step] = took;
	step_at = now;
	step = next;
}

/*
 * A tab draw over TAB_SLOW_MS goes to the log with what was on screen: the
 * steps' sums say a spike happened but not in which tab.
 */
#define TAB_SLOW_MS 40
#define TAB_SLOW_LINES 40
static void tab_slow(uint64_t began, uint32_t keys, uint32_t frame)
{
	static int lines;
	uint32_t ms = (uint32_t)((systemCounterGetTicks() - began) * 1000 /
				 (BUS_CLOCK / 64));

	if (ms < TAB_SLOW_MS || lines >= TAB_SLOW_LINES)
		return;
	lines++;
	log_line("slow tab %lu ms: tab %d menu %d page %d keys %08lx frame %lu\n",
		 (unsigned long)ms, (int)tab_shown(), (int)menu_open(),
		 menu_page(),
		 (unsigned long)keys, (unsigned long)frame);
}

static unsigned long ticks_us(uint32_t ticks, uint32_t frames)
{
	return (unsigned long)((uint64_t)ticks * 1000000 / (BUS_CLOCK / 64) /
			       frames);
}

/* a line naming each step's ticks as us, shared over the frames */
static void log_ticks(const char *what, const uint32_t *ticks, uint32_t frames)
{
	char line[320];
	int i, n = 0;

	for (i = 1; i < STEPS; i++)
		n += snprintf(line + n, sizeof(line) - n, " %s:%lu",
			      step_name[i], ticks_us(ticks[i], frames));
	log_line("%s:%s\n", what, line);
}

/* how long the music kept the card and the CPU, and any gap heard */
static void log_music(uint32_t frames)
{
	uint32_t reading, decoding;

	music_took(&reading, &decoding);
	log_line(
		"music %lu frames short, us a frame: reading %lu, decoding %lu\n",
		(unsigned long)music_short(), ticks_us(reading, frames),
		ticks_us(decoding, frames));
}

/* the steps' times to the log, and begun again */
static void log_steps(void)
{
	uint32_t busy = 0, frames = steps_frames ? steps_frames : 1;
	int i;

	for (i = 1; i < STEPS; i++)
		if (i != STEP_IDLE)
			busy += step_ticks[i];
	log_line("busy %lu of %d us a frame, %lu frames\n",
		 ticks_us(busy, frames), FRAME_US, (unsigned long)steps_frames);
	log_ticks("us a frame", step_ticks, frames);
	log_ticks("longest once, us", step_most, 1);
	log_music(frames);
	log_line("frames over %d ms: %lu, longest %lu ms\n", LONG_MS,
		 (unsigned long)long_frames, (unsigned long)frame_most);
	memset(step_ticks, 0, sizeof(step_ticks));
	memset(step_most, 0, sizeof(step_most));
	steps_frames = 0;
	long_frames = frame_most = 0;
}

/*
 * Where the loop was when the interrupt came. The BIOS pushes the
 * return address first on the IRQ stack, one instruction past it.
 */
static void show_pc(int row)
{
	uintptr_t top = (uintptr_t)__sp_irq;
	uint32_t pc = *(uint32_t *)(top - 4) - 4;
	char text[] = " pc 00000000 ";
	int i;

	for (i = 0; i < 8; i++)
		text[4 + i] = "0123456789abcdef"[pc >> (28 - 4 * i) & 15];
	page_text(row, 0, text, 0xFFFFFFFFu);
}

/* buttons pressed since the last report */
static uint32_t presses;

/* What the buttons go to, for a report of a game that takes none. */
static void log_keys(const struct xi_zone *z)
{
	log_line(
		"keys: %lu pressed, held %03lx, tab %d, status %d, for:%s%s%s%s%s%s%s%s%s%s%s\n",
		(unsigned long)presses, (unsigned long)keysHeld(), tab_shown(),
		z ? z->status : -1, chat_typing() ? " chat" : "",
		dialog_open() ? " dialog" : "",
		dialog_typing() ? " answer" : "",
		group_typing() ? " group" : "", ask_typing() ? " ask" : "",
		death_open() ? " death" : "", shop_open() ? " shop" : "",
		command_open() ? " command" : "", menu_open() ? " menu" : "",
		cutscene_running() ? " event" : "",
		z && (fishing_busy(z) || craft_busy(z)) ? " work" : "");
	presses = 0;
}

static void watch(void)
{
	static uint32_t seen;
	static int still;
	char text[] = " stuck at 00.0 s0 ";

	music_irq();
	if (loops != seen || signing_in) {
		seen = loops;
		still = 0;
		return;
	}
	/* a few samples, half a second apart, to see what a loop covers */
	++still;
	if (still > 180 && still <= 270 && !(still % 30))
		show_pc((still - 180) / 30 + 1);
	if (still != 180)
		return;
	text[10] = (char)('0' + step / 10 % 10);
	text[11] = (char)('0' + step % 10);
	text[13] = (char)('0' + sub % 10);
	text[16] = (char)('0' + sound_at() % 10);
	page_text(0, 0, text, 0xFFFFFFFFu);
	show_pc(1);
}

static void stop(const char *why)
{
	/* nothing feeds the stream here: it would repeat its last buffer */
	music_play(0);
	sound_silence();
	page_say("%s", why);
	for (;;)
		cothread_yield_irq(IRQ_VBLANK);
}

/*
 * Walks a character at pos by the D-pad, along the screen: right is the
 * camera's right, and up is away from it along the ground. speed is in
 * tenths of a yalm a second, as the server's. How far it went, in
 * yalms.
 */
static float walk_at(float pos[3], float *yaw, int speed, uint32_t held,
		     float dt)
{
	const float step = speed * 0.1f * dt;
	const float half = 0.70710678f;
	float sx = 0, sy = 0, mx, mz, x = pos[0], w = pos[2];
	float right[2], ahead[2];

	if (held & KEY_LEFT)
		sx -= 1;
	if (held & KEY_RIGHT)
		sx += 1;
	if (held & KEY_UP)
		sy += 1;
	if (held & KEY_DOWN)
		sy -= 1;
	if (!sx && !sy)
		return 0;
	if (sx && sy) {
		sx *= half;
		sy *= half;
	}
	map_ground(right, ahead);
	mx = (sx * right[0] + sy * ahead[0]) * step;
	mz = (sx * right[1] + sy * ahead[1]) * step;
	move_step(pos, mx, mz);
	*yaw = atan2f(-mz, mx);
	return hypotf(pos[0] - x, pos[2] - w);
}

static void to_fixed(const float pos[3], int32_t out[3])
{
	for (int i = 0; i < 3; i++)
		out[i] = (int32_t)(pos[i] * 256);
}

/* the part of a flat map the screen showed last, as map_view() takes it */
static struct {
	int x, y, zoom;
} view = { 0, 0, 256 };

/* entity i's place across the screen; 0 when it is not on it */
static int on_screen(const struct xi_zone *z, int i, int *x)
{
	int32_t at[3];
	int y, depth;

	to_fixed(z->entity[i].pos, at);
	map_project(at, x, &y, &depth);
	*x = (*x - view.x) * view.zoom >> 8;
	y = (y - view.y) * view.zoom >> 8;
	/* feet just below the screen still show the rest of someone */
	return *x >= 0 && *x < SCREEN_WIDTH && y >= 0 && y < SCREEN_HEIGHT + 32;
}

/* the next target to the right (dir 1) or left, or the nearest at first */
static void step_side(struct xi_zone *z, int dir)
{
	if (!z || !z->logged_in)
		return;
	if (g_target < 0)
		target_step(z, z->pos, z->yaw + (float)M_PI / 2, 1);
	else
		target_side(z, z->pos, dir, on_screen);
	log_line("target %d by side %d\n", g_target, dir);
}

/* B is the camera's and the targets' till let go, and was used for them */
static bool b_ours, b_used;

/*
 * Y held turns a 3D map's camera with the D-pad's left and right, tilts
 * it with up and down, and brings it closer with L or further with R.
 * B held brings it closer with up and further with down, and picks the
 * next target to the left or right, on any map. A tap of B on its own is
 * given back on its release. Y or B pressed while L or R is held is the
 * cross bar's. Takes the keys used here out of held and down. True when
 * the camera moved.
 */
static bool camera_keys(struct xi_zone *z, uint32_t *held, uint32_t *down,
			uint32_t up, float dt)
{
	const uint32_t pad = KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT;
	const uint32_t lr = KEY_L | KEY_R;
	static bool y_ours;
	float yaw = map_yaw(), tilt = 0;
	int closer = 0;

	if (*down & KEY_Y)
		y_ours = map_is_3d() && !(*held & lr);
	if (*down & KEY_B)
		b_ours = !(*held & lr);
	if (*held & KEY_Y && y_ours) {
		if (*held & KEY_LEFT)
			yaw -= TURN_RATE * dt;
		if (*held & KEY_RIGHT)
			yaw += TURN_RATE * dt;
		if (*held & KEY_UP)
			tilt -= TILT_RATE * dt;
		if (*held & KEY_DOWN)
			tilt += TILT_RATE * dt;
		if (*held & KEY_L)
			closer += (int)(ZOOM_RATE * dt);
		if (*held & KEY_R)
			closer -= (int)(ZOOM_RATE * dt);
		*held &= ~(pad | lr);
		*down &= ~(pad | lr | KEY_Y);
	} else if (*held & KEY_B && b_ours) {
		if (*held & pad)
			b_used = true;
		if (*held & KEY_UP)
			closer += (int)(ZOOM_RATE * dt);
		if (*held & KEY_DOWN)
			closer -= (int)(ZOOM_RATE * dt);
		if (*down & (KEY_LEFT | KEY_RIGHT))
			step_side(z, *down & KEY_RIGHT ? 1 : -1);
		*held &= ~pad;
		*down &= ~pad;
	}
	if (b_ours)
		*down &= ~KEY_B;
	if (up & KEY_B && b_ours) {
		if (!b_used)
			*down |= KEY_B;
		b_ours = b_used = false;
	}
	if (!map_is_3d())
		return false;
	if (tilt != 0 || closer)
		map_tilt(tilt, closer);
	return (yaw != map_yaw() && map_set_yaw(yaw)) || tilt != 0 || closer;
}

/* Y tapped twice within this is the map. */
#define DOUBLE_TAP_MS 350

/*
 * Y pressed and let go on its own, with no camera key used between. The
 * camera and L or R held keep the button, as do the pages. Called every
 * frame with the keys as read.
 */
static bool y_tap(uint32_t held, uint32_t down, uint32_t up, bool free)
{
	const uint32_t used = KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT |
			      KEY_L | KEY_R;
	static bool ours;

	if (down & KEY_Y)
		ours = free && !(held & used);
	if (held & KEY_Y && held & used)
		ours = false;
	if (up & KEY_Y && ours) {
		ours = false;
		return true;
	}
	return false;
}

/*
 * Auto run: UP tapped twice within DOUBLE_TAP_MS runs us ahead, with
 * left and right still steering. UP tapped twice again or DOWN stops it,
 * as does anything that takes the D-pad. While Y, B, L or R is held
 * the D-pad is the camera's or the cross bar's: its presses are not
 * taps, and the run goes on. Called every frame; true while it runs.
 */
static bool autorun(uint32_t down, bool blocked)
{
	static bool on;
	static uint64_t last;
	uint64_t now;

	if (blocked || down & KEY_DOWN) {
		on = false;
		last = 0;
		return false;
	}
	if (!(down & KEY_UP))
		return on;
	now = xi_ms();
	if (last && now - last < DOUBLE_TAP_MS) {
		on = !on;
		last = 0;
	} else {
		last = now;
	}
	return on;
}

/* the server's logout countdown, and when we asked (0 for none) */
#define LOGOUT_MS 30000
static uint64_t logout_at;

/*
 * The Log tab's L3: with a target, the camera locks on it or lets go;
 * with none, we sit to rest or stand up, as /heal does.
 */
static void button_l3(struct xi_zone *z)
{
	const struct xi_entity *self;

	if (g_target >= 0) {
		camera_set_locked(!camera_locked());
		return;
	}
	if (!z || !z->logged_in)
		return;
	self = z->self_index < XI_ENTITIES ? &z->entity[z->self_index] : NULL;
	if (self && self->status == 33)
		xi_zone_stand(z);
	else
		xi_zone_rest(z);
}

/*
 * Turns a 3D map's camera to face the target while the camera is locked
 * on it, and us too when we stand. False once the lock lets go: the
 * target is gone or the map is not 3D.
 */
static bool lock_on_target(struct xi_zone *z, bool moving)
{
	const struct xi_entity *t;
	float dx, dz;

	if (!camera_locked())
		return false;
	if (!z || g_target < 0 || !z->entity[g_target].seen || !map_is_3d()) {
		camera_set_locked(false);
		return false;
	}
	t = &z->entity[g_target];
	dx = t->pos[0] - z->pos[0];
	dz = t->pos[2] - z->pos[2];
	if (dx * dx + dz * dz < 0.01f)
		return true;
	map_set_yaw(atan2f(dx, dz) * 180.0f / (float)M_PI);
	if (!moving)
		z->yaw = atan2f(-dz, dx);
	return true;
}

/*
 * Swings a 3D map's camera round behind a character walking at yaw (the
 * game's: radians, 0 east), at most FOLLOW_RATE degrees a second.
 */
static void follow(float yaw, float dt)
{
	float behind = atan2f(cosf(yaw), -sinf(yaw)) * 180.0f / (float)M_PI;
	float turn = fmodf(behind - map_yaw() + 540.0f, 360.0f) - 180.0f;
	float most = FOLLOW_RATE * dt;

	if (turn > most)
		turn = most;
	if (turn < -most)
		turn = -most;
	map_set_yaw(map_yaw() + turn);
}

/* a second of slack, and how long the server is silent once it is over */
#define LOGOUT_SLACK_MS 1000
#define LOGOUT_QUIET_MS 4000

/*
 * Watches the countdown. The server says once that we are out, in a
 * packet that can be lost, and then never speaks again: its silence as
 * the countdown ends is the logout too, not a lost link. Standing up
 * cancels the countdown.
 */
static void logout_watch(const struct xi_zone *z)
{
	static bool rested;

	if (!logout_at) {
		rested = false;
		return;
	}
	if (z->status == 33) {
		rested = true;
	} else if (rested) {
		logout_at = 0;
		return;
	}
	if (xi_ms() - logout_at >= LOGOUT_MS - LOGOUT_SLACK_MS &&
	    net_quiet_ms() >= LOGOUT_QUIET_MS) {
		log_line("logged out: the server is silent\n");
		net_leave();
	}
}

/* asks the server to log us out; asked again, leaves without the wait */
static void log_out(struct xi_zone *z)
{
	uint64_t now = xi_ms();

	if (logout_at && now - logout_at < LOGOUT_MS) {
		logout_at = 0;
		net_leave();
	} else {
		xi_zone_logout(z);
		logout_at = now;
	}
	log_line("logging out\n");
}

static float walk(struct xi_zone *z, uint32_t held, float dt)
{
	int speed = z->speed ? z->speed : 40;

	if (follow_on()) {
		/* a push of the pad is ours again */
		if (held & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT))
			follow_stop();
		else
			return follow_step(z, z->pos, &z->yaw, speed, dt);
	}
	return walk_at(z->pos, &z->yaw, speed, held, dt);
}

/* the server's status of a rider (a chocobo or other mount), synthesizing */
#define STATUS_CHOCOBO 5
#define STATUS_MOUNT 85
#define STATUS_SYNTH 44

/* The motion a character holds while it stands, by its status. */
static int standing(int status)
{
	switch (status) {
	case 1:
		return MOTION_BATTLE;
	case 2:
	case 3:
		return MOTION_DEAD;
	case 33:
		return MOTION_REST;
	default:
		return MOTION_IDLE;
	}
}

/*
 * LandSandBoat's fishing statuses, old (38 to 43, 50 to 53) and new (56
 * to 62): the motion played once on coming to each, or -1, and the one
 * held after it, as the game's client has them
 */
static const struct {
	uint8_t status;
	int8_t once, held;
} fishing[] = {
	{ 6, MOTION_FISH_CAST, MOTION_FISH_WAIT },
	{ 50, MOTION_FISH_CAST, MOTION_FISH_WAIT },
	{ 56, MOTION_FISH_CAST, MOTION_FISH_WAIT },
	{ 38, -1, MOTION_FIGHT },
	{ 51, -1, MOTION_FIGHT },
	{ 57, -1, MOTION_FIGHT },
	{ 52, -1, MOTION_FIGHT2 },
	{ 53, -1, MOTION_FIGHT3 },
	{ 39, MOTION_FISH_CATCH, MOTION_FISH_DONE },
	{ 58, MOTION_FISH_CATCH, MOTION_FISH_DONE },
	{ 40, MOTION_ROD_BREAK, MOTION_FISH_BROKEN },
	{ 59, MOTION_ROD_BREAK, MOTION_FISH_BROKEN },
	{ 41, MOTION_LINE_BREAK, MOTION_FISH_DONE },
	{ 60, MOTION_LINE_BREAK, MOTION_FISH_DONE },
	{ 42, MOTION_FISH_MONSTER, MOTION_FISH_DONE },
	{ 61, MOTION_FISH_MONSTER, MOTION_FISH_DONE },
	{ 43, MOTION_FISH_STOP, MOTION_FISH_DONE },
	{ 62, MOTION_FISH_STOP, MOTION_FISH_DONE },
};

/* how far a character's synthesizing or fishing has gone */
struct work {
	uint8_t status;
	/* a synthesis is over and the character has yet to get up */
	bool up;
	/* when the status's first motion started; 0 before it can be shown */
	uint64_t since;
};

/*
 * Fighting, a character is drawn from the battle layers of its main
 * hand's kind, with its weapons; shooting, from those of its ranged
 * weapon's class; else from its still layers. A rider has layers of its
 * own, and neither.
 */
static void take_stance(struct gear_look *look, int motion)
{
	int kind = -1;
	int named = motion;
	bool emote = motion >= MOTION_NAMED && !(look && look->ride);

	if (!look)
		return;
	if (look->ride || motion >= MOTION_NAMED)
		motion = MOTION_IDLE;
	if (motion == MOTION_BATTLE || motion >= MOTION_ATTACK0)
		kind = gear_kind(look->race, look->weapon[0]);
	look->kind = kind > 0 ? (uint8_t)kind : 0;
	look->shot = 0;
	if (motion >= MOTION_DRAW && motion <= MOTION_SHOT)
		look->shot = (uint8_t)gear_shot(look->race, look->weapon[2]);
	look->work = 0;
	look->emote = emote ? (uint8_t)(named - MOTION_NAMED) : 0;
	if (emote)
		look->work = GEAR_EMOTE;
	else if (motion >= MOTION_KNEEL)
		look->work = motion >= MOTION_FISH_CAST ? GEAR_FISH :
							  GEAR_CRAFT;
}

/*
 * A character's motion for going pace yalms a second, and its phase
 * (0 to 1) moved on by dt seconds. base is its motion speed base, and
 * still the motion it holds while it stands. The motion's length comes
 * from its layers (look) when they are there, else from its sprite.
 */
static int gait(float pace, int base, int still, int sprite,
		struct gear_look *look, float dt, float *phase)
{
	float rate = 1;
	int motion, ms;

	if (pace < 0.05f)
		motion = still;
	else if (walk_walks(pace, base, &rate))
		motion = MOTION_WALK;
	else
		motion = MOTION_RUN;
	take_stance(look, motion);
	ms = look && gear_ready(look) ? gear_cycle_ms(look, motion) : 0;
	if (!ms)
		ms = npc_cycle_ms(sprite, motion);
	if (ms) {
		*phase += dt * 1000 * rate / ms;
		*phase -= (int)*phase;
	}
	return motion;
}

/* Draws the character the offline viewer walks, a Hume with no gear. */
static void add_offline_self(const float pos[3], float yaw, float pace,
			     float dt)
{
	static float phase;
	int32_t at[3];
	int sprite = npc_sprite(OFFLINE_RACE, NULL), motion;

	to_fixed(pos, at);
	motion = gait(pace, OFFLINE_SPEED, standing(0), sprite, NULL, dt,
		      &phase);
	npc_add(OFFLINE_SELF, at, yaw, sprite, NULL, motion,
		(uint16_t)(phase * 65535), NULL);
}

/*
 * The sprite model tools/crystal_nds.py draws for a home point crystal,
 * whose own model is a world object the character sprites lack.
 */
#define CRYSTAL_MODEL 65535

static bool is_crystal(const struct xi_entity *e)
{
	return !strncmp(e->name, "Home Point", 10) ||
	       !strncmp(e->name, "HomePoint", 9);
}

/*
 * The race, face, armour and weapons of a player or an NPC dressed as
 * one, or NULL.
 */
static struct gear_look *look_of(const struct xi_entity *e,
				 struct gear_look *look)
{
	int i;

	/* a child (race over 8) has no gear layers, only its sprite */
	if (!e->seen || e->race > 8 || is_crystal(e) ||
	    (e->kind != XI_PLAYER && e->kind != XI_DRESSED))
		return NULL;
	memset(look, 0, sizeof(*look));
	look->race = e->race;
	look->ride = e->status == STATUS_CHOCOBO || e->status == STATUS_MOUNT;
	look->mount = e->status == STATUS_MOUNT ? e->mount : 0;
	look->face = e->look[0];
	for (i = 0; i < 5; i++)
		look->armour[i] = e->look[i + 1];
	look->weapon[0] = e->look[6];
	look->weapon[1] = e->look[7];
	look->weapon[2] = e->look[8];
	return look;
}

/*
 * The sprite of a character the server tells of, for when the layers
 * of its Look are not all there; -1 for none.
 */
static int sprite_of(const struct xi_entity *e)
{
	if (is_crystal(e))
		return npc_model_sprite(CRYSTAL_MODEL);
	if (e->kind == XI_MODEL)
		return npc_model_sprite(e->model);
	return npc_sprite(e->race, e->kind == XI_DRESSED ? e->look : NULL);
}

/*
 * Puts us and the characters the server tells of among the sprites: its
 * players, NPCs dressed as players, and NPCs and monsters of a model.
 * pace is how fast we went this frame, in yalms a second. The others
 * are drawn between the places the server gives (walk.c).
 */
/*
 * Our own look: the server sends no 0x00D for us, so it is the last
 * 0x051's (after a change of gear), else the character list's
 */
static struct gear_look *our_look(const struct xi_zone *z,
				  struct gear_look *look)
{
	const struct xi_entity *e = z->self_index < XI_ENTITIES ?
					    &z->entity[z->self_index] :
					    NULL;
	const uint16_t *from = NULL;
	int i;

	memset(look, 0, sizeof(*look));
	if (e && e->race) {
		look->race = e->race;
		from = e->look;
	}
	for (i = 0; !from && i < z->login->ncharacters; i++)
		if (z->login->characters[i].id == z->login->character) {
			look->race = z->login->characters[i].race;
			from = z->login->characters[i].look;
		}
	if (!from)
		return NULL;
	look->ride = z->status == STATUS_CHOCOBO || z->status == STATUS_MOUNT;
	look->mount = z->status == STATUS_MOUNT ? z->mount : 0;
	look->face = from[0];
	for (i = 0; i < 5; i++)
		look->armour[i] = from[i + 1];
	look->weapon[0] = from[6];
	look->weapon[1] = from[7];
	look->weapon[2] = from[8];
	{
		static struct gear_look was;

		if (memcmp(&was, look, sizeof(was))) {
			was = *look;
			log_line(
				"our look: %d %x %x %x %x %x %x %x %x s%d m%d\n",
				look->race, look->face, look->armour[0],
				look->armour[1], look->armour[2],
				look->armour[3], look->armour[4],
				look->weapon[0], look->weapon[1], z->status,
				z->mount);
		}
	}
	return look;
}

/* yalms: past this the screen does not reach, so no gear is read */
#define DRESS_REACH 20.0f
/* the most a character is moved to stand on the floor (yalms) */
#define SNAP_MAX 3.0f
/* a floor this little above one is a step or a slope, not a counter */
#define SNAP_STEP 0.6f
/* yalms either way: characters further are not drawn or moved */
#define SHOW_REACH 24.0f

/*
 * A character dead (motion MOTION_DEAD): its fall played once from when
 * it died (*since, 0 while it lives), then it lies still
 */
static int fallen(uint64_t *since, int motion, int sprite,
		  const struct gear_look *look, uint16_t *phase)
{
	uint64_t now = xi_ms();
	int ms;

	if (motion != MOTION_DEAD) {
		*since = 0;
		return motion;
	}
	if (!*since)
		*since = now;
	ms = look && gear_ready(look) ? gear_cycle_ms(look, MOTION_DYING) :
					npc_cycle_ms(sprite, MOTION_DYING);
	if (!ms || now - *since >= (uint64_t)ms)
		return MOTION_DEAD;
	*phase = (uint16_t)((now - *since) * 65535 / ms);
	return MOTION_DYING;
}

/*
 * The motion and phase of a character synthesizing or fishing, or getting
 * up from a synthesis; else motion as given. A status's first motion
 * plays through, then its held one loops, but the poses after a catch or
 * a broken rod stop at their end. The clock starts when the layers are
 * there to show it.
 */
static int worked(struct work *w, int status, int motion,
		  struct gear_look *look, uint16_t *phase)
{
	int once = -1, held = -1, ms;
	uint64_t elapsed;
	bool stops;

	if (status != w->status) {
		w->up = w->status == STATUS_SYNTH;
		w->status = (uint8_t)status;
		w->since = 0;
	}
	if (!look || look->ride || motion == MOTION_WALK ||
	    motion == MOTION_RUN || motion == MOTION_DEAD) {
		w->up = false;
		w->since = 0;
		return motion;
	}
	if (status == STATUS_SYNTH) {
		once = MOTION_KNEEL;
		held = MOTION_SYNTH;
	}
	for (size_t i = 0; i < ARRAY_SIZE(fishing); i++)
		if (fishing[i].status == status) {
			once = fishing[i].once;
			held = fishing[i].held;
		}
	if (held < 0) {
		if (!w->up)
			return motion;
		once = MOTION_GETUP;
	}
	take_stance(look, once >= 0 ? once : held);
	if (!gear_ready(look))
		return once >= 0 ? once : held;
	if (!w->since)
		w->since = xi_ms();
	elapsed = xi_ms() - w->since;
	if (once >= 0) {
		ms = gear_cycle_ms(look, once);
		if (elapsed < (uint64_t)ms) {
			*phase = (uint16_t)(elapsed * 65535 / ms);
			return once;
		}
		elapsed -= ms;
		if (held < 0) {
			w->up = false;
			return motion;
		}
	}
	stops = held == MOTION_FISH_DONE || held == MOTION_FISH_BROKEN;
	ms = gear_cycle_ms(look, held);
	if (ms)
		*phase = stops && elapsed >= (uint64_t)ms ?
				 65535 :
				 (uint16_t)(elapsed % ms * 65535 / ms);
	return held;
}

#define EMOTE_LOAD_MS 3000

/*
 * The swing, shot or emote id plays, with its phase, or -1. An emote
 * lasts one cycle of its motion, which its layers or sprite say; one
 * they lack is not played.
 */
static int swung(uint32_t id, struct gear_look *look, int sprite,
		 uint16_t *phase)
{
	int motion = battle_motion(id, phase), ms;
	uint32_t t;

	if (motion < MOTION_NAMED)
		return motion;
	take_stance(look, motion);
	ms = look && gear_ready(look) ? gear_cycle_ms(look, motion) : 0;
	if (!ms)
		ms = npc_cycle_ms(sprite, motion);
	t = battle_elapsed(id);
	/* the layers load a few a frame: wait for them before giving up */
	if (!ms && t < EMOTE_LOAD_MS)
		return -1;
	if (!ms || t >= (uint32_t)ms) {
		if (!ms)
			log_line("emote %u: no layers, ready %d\n", motion,
				 look && gear_ready(look));
		battle_stop(id);
		return -1;
	}
	*phase = (uint16_t)((uint64_t)t * 65535 / ms);
	return motion;
}

/*
 * add_characters()'s parts, timed for the log with the most characters
 * given gear in a frame
 */
enum { PART_OURS, PART_LOOP, PART_WALK, PART_GAIT, PART_ADD, PARTS };
static uint32_t part_ticks[PARTS], parts_chars;
static uint64_t part_at;
static int dressed_most;

static void part_end(int part)
{
	uint64_t now = systemCounterGetTicks();

	part_ticks[part] += (uint32_t)(now - part_at);
	part_at = now;
}

static void log_parts(void)
{
	static const char *const name[PARTS] = { "ours", "loop", "walk",
						 "gait", "add" };
	char line[120];
	int i, n = 0, begun, dropped, behind, reads, looks;
	struct npc_work work;

	for (i = 0; i < PARTS; i++)
		n += snprintf(line + n, sizeof(line) - n, " %s:%lu", name[i],
			      ticks_us(part_ticks[i], 1000));
	log_line("characters ms:%s, %lu handled\n", line,
		 (unsigned long)parts_chars);
	gear_counts(&reads, &looks);
	log_line("gear: %d dressed at most, %d read, %d let go\n", dressed_most,
		 reads, looks);
	work = npc_worked();
	log_line(
		"pictures: %lu drawn again (%lu dressed, %lu not there), %lu unpacked, %lu ms\n",
		(unsigned long)work.drawn, (unsigned long)work.dressed,
		(unsigned long)work.missing, (unsigned long)work.unpacked,
		ticks_us(work.ticks, 1000));
	map_loads(&begun, &dropped, &behind);
	log_line("map chunks: %d loaded, %d given up, %d frames behind\n",
		 begun, dropped, behind);
	memset(part_ticks, 0, sizeof(part_ticks));
	parts_chars = 0;
	dressed_most = 0;
}

/*
 * What is kept between frames for a character drawn. Only those near are
 * drawn, so these are a pool and not a slot for every entity index.
 */
#define POSES 128
struct pose {
	uint64_t died;
	struct work work;
	float phase;
	uint32_t used; /* the frame it was last drawn in, 0 never */
	float floor_at[3], floor_off; /* floor_under()'s last */
	bool floor_found;
	uint16_t entity;
};

/* entity i's pose, taking over the one longest unused for a newcomer */
static struct pose *pose_for(int i, uint32_t frame)
{
	static struct pose poses[POSES];
	static uint8_t slot[XI_ENTITIES]; /* each one's pose, plus 1 */
	struct pose *p = &poses[0];
	int k;

	if (slot[i]) {
		p = &poses[slot[i] - 1];
	} else {
		for (k = 1; k < POSES; k++)
			if (poses[k].used < p->used)
				p = &poses[k];
		if (p->used)
			slot[p->entity] = 0;
		memset(p, 0, sizeof(*p));
		p->entity = (uint16_t)i;
		slot[i] = (uint8_t)(p - poses + 1);
	}
	p->used = frame;
	return p;
}

/*
 * The characters near enough to be drawn, or nearly so, looked for every
 * NEAR_EVERY frames.
 */
#define NEAR_EVERY 4
#define NEAR_MOST 256
#define NEAR_REACH (SHOW_REACH + 4.0f)
static uint16_t near_list[NEAR_MOST];
static int nnear;

static void find_near(const struct xi_zone *z)
{
	static int32_t away[NEAR_MOST];
	const uint16_t *list;
	int j, k, n = entities_listed(&list);

	nnear = 0;
	for (k = 0; k < n; k++) {
		const struct xi_entity *e = &z->entity[list[k]];
		int32_t dx, dz, d;

		if (!e->seen)
			continue;
		dx = (int32_t)((e->pos[0] - z->pos[0]) * 16);
		dz = (int32_t)((e->pos[2] - z->pos[2]) * 16);
		if (abs(dx) >= (int)(NEAR_REACH * 16) ||
		    abs(dz) >= (int)(NEAR_REACH * 16))
			continue;
		d = dx * dx + dz * dz;
		if (nnear < NEAR_MOST)
			nnear++;
		else if (d >= away[NEAR_MOST - 1])
			continue;
		for (j = nnear - 1; j > 0 && away[j - 1] > d; j--) {
			away[j] = away[j - 1];
			near_list[j] = near_list[j - 1];
		}
		away[j] = d;
		near_list[j] = list[k];
	}
}

/*
 * How far the floor under a character is from the height the server
 * gives. That height is for where the character is, but it is drawn
 * behind that on a slope, so it can stand inside the ground. One who
 * walks is looked for every few frames, one who stands only once.
 * col_floor() gives the highest floor in reach, which for one beside a
 * counter or under an awning is its top: the nearer of two is taken.
 */
static float floor_under(struct pose *p, const float place[3], bool turn)
{
	float h, low;

	if (!turn || (p->floor_found &&
		      !memcmp(p->floor_at, place, sizeof(p->floor_at))))
		return p->floor_off;
	memcpy(p->floor_at, place, sizeof(p->floor_at));
	p->floor_off = 0.0f;
	p->floor_found =
		col_floor(place[0], place[1], place[2], SNAP_MAX, 0, &h);
	if (p->floor_found &&
	    col_floor(place[0], place[1], place[2], SNAP_STEP, 0, &low) &&
	    fabsf(low - place[1]) < fabsf(h - place[1]))
		h = low;
	if (p->floor_found && fabsf(h - place[1]) < SNAP_MAX)
		p->floor_off = h - place[1];
	return p->floor_off;
}

static void add_characters(const struct xi_zone *z, float pace, float dt)
{
	static float our_phase;
	static uint64_t we_died;
	static struct work our_work;
	static uint32_t frame;
	struct pose *pose;
	struct gear_look look;
	struct gear_look *dress = NULL;
	int32_t at[3];
	int i, k, motion, sprite, swing, dressed = 0;
	uint16_t phase;

	part_at = systemCounterGetTicks();
	to_fixed(z->pos, at);
	sprite = npc_sprite(net_race(), NULL);
	dress = our_look(z, &look);
	motion = gait(pace, z->speed_base, standing(z->status), sprite, dress,
		      dt, &our_phase);
	phase = (uint16_t)(our_phase * 65535);
	motion = fallen(&we_died, motion, sprite, dress, &phase);
	motion = worked(&our_work, z->status, motion, dress, &phase);
	swing = swung(z->login->character, dress, sprite, &phase);
	take_stance(dress, swing >= 0 ? swing : motion);
	if (!cutscene_hides(z->login->character))
		npc_add(z->login->character, at, z->yaw, sprite, dress,
			swing >= 0 ? swing : motion, phase, NULL);
	part_end(PART_OURS);
	frame++;
	if (!(frame % NEAR_EVERY))
		find_near(z);
	for (k = 0; k < nnear; k++) {
		const struct xi_entity *e = &z->entity[near_list[k]];
		float place[3], their_pace, dx, dz;

		i = near_list[k];
		if ((e->kind != XI_PLAYER && e->kind != XI_DRESSED &&
		     e->kind != XI_MODEL) ||
		    !e->seen || e->id == z->login->character ||
		    (e->hidden && !cutscene_shows(e->id)) ||
		    cutscene_hides(e->id))
			continue;
		/*
		 * the DS does its sums without a float unit: those the
		 * screen cannot show are left before any
		 */
		dx = e->pos[0] - z->pos[0];
		dz = e->pos[2] - z->pos[2];
		if (dx > SHOW_REACH || dx < -SHOW_REACH || dz > SHOW_REACH ||
		    dz < -SHOW_REACH)
			continue;
		sprite = sprite_of(e);
		/* gear only for those near enough to be on the screen */
		dress = dx * dx + dz * dz < DRESS_REACH * DRESS_REACH ?
				look_of(e, &look) :
				NULL;
		if (sprite < 0 && !dress)
			continue;
		dressed += dress != NULL;
		part_end(PART_LOOP);
		parts_chars++;
		walk_step(i, e->pos[0], e->pos[2], xi_ms(), place, &their_pace);
		place[2] = place[1];
		place[1] = e->pos[1];
		pose = pose_for(i, frame);
		if (map_is_3d() && col_ready())
			place[1] += floor_under(pose, place,
						((frame + i) & 3) == 0);
		to_fixed(place, at);
		part_end(PART_WALK);
		motion = gait(their_pace, e->speed_base, standing(e->status),
			      sprite, dress, dt, &pose->phase);
		phase = (uint16_t)(pose->phase * 65535);
		motion = fallen(&pose->died, motion, sprite, dress, &phase);
		motion = worked(&pose->work, e->status, motion, dress, &phase);
		swing = swung(e->id, dress, sprite, &phase);
		take_stance(dress, swing >= 0 ? swing : motion);
		part_end(PART_GAIT);
		npc_add(e->id, at, e->yaw, sprite, dress,
			swing >= 0 ? swing : motion, phase, e->name);
		part_end(PART_ADD);
	}
	part_end(PART_LOOP);
	if (dressed > dressed_most)
		dressed_most = dressed;
}

/*
 * The room we stand in (map.h), 0 outdoors. We leave a room only after
 * a few frames outside it, so a doorway does not flicker.
 */
static int room_for(const int32_t at[3])
{
	static int room, away;
	int r = map_room_at(at);

	if (r) {
		room = r;
		away = 0;
	} else if (room && ++away > 10) {
		room = 0;
		away = 0;
	}
	return room;
}

/*
 * Offline, the viewer plays these effects in turn, every DEMO_MS, from
 * DEMO_FROM (1/256 yalm) west of where we stand to us, to see them
 */
#define DEMO_MS 4000
#define DEMO_FROM (3 * 256)
#define DEMOS 4
static const int demo[DEMOS] = { 959, 144, 1, 280 };

static void demo_effects(const int32_t at[3])
{
	static uint64_t next;
	static unsigned int k;
	int32_t from[3] = { at[0] - DEMO_FROM, at[1], at[2] };

	if (xi_ms() < next)
		return;
	next = xi_ms() + DEMO_MS;
	fx_play(demo[k++ % DEMOS], 0, 0, from, at);
}

/* How dark all but the room is, 0 to 16 */
static int dark;

/*
 * Writes the darkening to the hardware in the vertical blank: the map
 * layer (2, or 0 for a 3D map) fades, and the room (layer 3) and the
 * sprites do not. The
 * semi-transparent sprites, the effects' glow (fx.h), are added to the
 * map's two layers.
 */
static void shade_vblank(void)
{
	REG_BLDALPHA = BLDALPHA_EVA(16) | BLDALPHA_EVB(16);
	int fade = cutscene_fade();

	REG_BLDCNT = BLEND_FADE_BLACK | BLEND_SRC_BG0 | BLEND_SRC_BG2 |
		     BLEND_SRC_BACKDROP | BLEND_DST_BG0 | BLEND_DST_BG2 |
		     BLEND_DST_BG3;
	REG_BLDY = BLDY_EVY(dark > map3d_night() ? dark : map3d_night());
	/* an event's fade takes the room and the characters too */
	if (fade) {
		REG_BLDCNT = (fade < 0 ? BLEND_FADE_BLACK : BLEND_FADE_WHITE) |
			     BLEND_SRC_BG0 | BLEND_SRC_BG2 | BLEND_SRC_BG3 |
			     BLEND_SRC_SPRITE | BLEND_SRC_BACKDROP |
			     BLEND_DST_BG0 | BLEND_DST_BG2 | BLEND_DST_BG3;
		REG_BLDY = BLDY_EVY(abs(fade));
	}
}

/* the loading screen's black, else the lightning's white */
static void bright_vblank(void)
{
	int black = loading_dark(), white = weather_flash();

	REG_MASTER_BRIGHT = black ? 2 << 14 | black :
			    white ? 1 << 14 | white :
				    0;
}

/* the largest block the heap can give, in KB: what is left to load into */
static int largest_free_kb(void)
{
	int lo = 0, hi = 16 * 1024;

	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;
		void *volatile p = malloc((size_t)mid << 10);

		if (p)
			lo = mid;
		else
			hi = mid - 1;
		free(p);
	}
	return lo;
}

/* all the heap has left, its holes and what it has yet to claim */
static int total_free_kb(void)
{
	struct mallinfo m = mallinfo();

	return (int)((m.fordblks + (getHeapLimit() - getHeapEnd())) >> 10);
}

/* a problem, on the Log tab and in the log file */
static void say_problem(const char *fmt, int zone)
{
	char line[64];

	snprintf(line, sizeof(line), fmt, zone);
	chat_line(0, line);
	log_line("%s\n", line);
}

/* the loading screen's steps in open_zone */
#define OPEN_STEPS 4

/*
 * Opens a zone's map, NPCs and collision from the data folder, in
 * place of the zone's open. Inside our Mog House, room's in place of the
 * town's; else room is 0.
 */
static void open_zone(int zone, int room)
{
	char dir[64];

	house_close();
	ships_close();
	loading_begin(zone);
	snprintf(dir, sizeof(dir), room ? "%s/maps/mh%d" : "%s/maps/%d",
		 data_dir(), room ? room : zone);
	if (map_open(dir))
		say_problem("No map for zone %d.", zone);
	if (room)
		map3d_indoors();
	else
		map3d_sky(zone);
	loading_step(1, OPEN_STEPS);
	doors_open(dir);
	if (npc_open(dir) && !room)
		say_problem("No NPCs in zone %d.", zone);
	loading_step(2, OPEN_STEPS);
	if (room ? !move_open_room(room) : !move_open(zone))
		say_problem("No collision for zone %d.", zone);
	if (room)
		house_open(room);
	loading_step(3, OPEN_STEPS);
	log_line("zone %d room %d open, %d KB free, %d in one piece\n", zone,
		 room, total_free_kb(), largest_free_kb());
	lines_open(zone);
	dialog_zone(zone);
	loading_step(OPEN_STEPS, OPEN_STEPS);
}

/*
 * Earth seconds from Vana'diel's epoch: the server's clock online, the
 * DS's offline. A Vana'diel hour is 144 of them.
 */
static double vana_seconds(const struct xi_zone *z)
{
	return z ? z->vana_seconds + (double)(xi_ms() - z->vana_ms) / 1000.0 :
		   (double)time(NULL);
}

#define AURORA_WEATHER 16

/*
 * Whether the zone's collision is over our head, so the rain stops under
 * a roof. A line goes up ROOF_UP yalms from ROOF_FROM over our feet,
 * clear of the floor we stand on, every 16 frames (FFXI's up is -y).
 */
#define ROOF_FROM 2.0f
#define ROOF_UP 30.0f
static bool roofed(const float at[3], unsigned int frames)
{
	static bool over;

	if (!(frames & 15)) {
		float from[3] = { at[0], at[1] - ROOF_FROM, at[2] };
		float to[3] = { at[0], at[1] - ROOF_FROM - ROOF_UP, at[2] };

		over = col_ready() && col_ray(from, to, 0) < 1.0f;
	}
	return over;
}

/* the weather the sky last showed, for the falling rain and snow */
static int sky_weather;

/* the sky's colours from the hour and the weather, fine offline */
static void sky_now(const struct xi_zone *z)
{
	double seconds = vana_seconds(z);
	float hour = (float)fmod(seconds / 144.0, 24.0);
	/* settings.txt's weather_offline=, to try one with no server */
	int weather = z ? z->weather :
			  atoi(settings_get("weather_offline", "0"));

	/* a scene has its own hour, and the weather of the place it was made */
	if (ev_hour() >= 0)
		hour = (float)(ev_hour() % 24);
	if (ev_weather() >= 0)
		weather = ev_weather();
	else if (cutscene_area())
		weather = AURORA_WEATHER;
	map3d_weather(hour, weather);
	if (weather != sky_weather)
		log_line("weather %d\n", weather);
	sky_weather = weather;
	if (cutscene_area() == 541)
		map3d_scene_sky();
}

/* how many characters are near enough to target */
static int targets_near(const struct xi_zone *z)
{
	int i, n = 0;

	for (i = 0; i < XI_ENTITIES; i++)
		if (target_ok(z, i) &&
		    target_distance(z, z->pos, i) <= TARGET_REACH)
			n++;
	return n;
}

/* the Info tab: how the client is doing */
static void draw_info(struct xi_zone *z, int fps, int walk_ms, int cx, int cy,
		      int room, const char *near)
{
	char line[PAGE_COLS + 1];
	int y = TAB_Y + 1;

	page_frame(0, TAB_Y, PAGE_COLS, TAB_ROWS, false);
	snprintf(line, sizeof(line), "%d fps, walk %d ms", fps, walk_ms);
	page_text(y++, 1, line, 0xFFFFFFFFu);
	snprintf(line, sizeof(line), "pixel %d %d  room %d", cx, cy, room);
	page_text(y++, 1, line, 0xFFFFFFFFu);
	page_text(y++, 1, near ? near : "", 0xFFFFFFFFu);
	snprintf(line, sizeof(line), "%s, %s, %d KB free", data_dir(),
		 isDSiMode() ? "DSi" : "DS", largest_free_kb());
	page_text(y++, 1, line, 0x9090A0FFu);
	if (!z)
		return;
	snprintf(line, sizeof(line), "zone %u at %.1f %.1f %.1f", z->zone,
		 (double)z->pos[0], (double)z->pos[1], (double)z->pos[2]);
	page_text(y++, 1, line, 0xFFFFFFFFu);
	snprintf(line, sizeof(line), "packets %lu, %lu unread",
		 (unsigned long)z->received, (unsigned long)z->unreadable);
	page_text(y++, 1, line, 0xFFFFFFFFu);
	snprintf(line, sizeof(line), "recv failed %lu (%d)",
		 (unsigned long)z->recv_failed, z->recv_error);
	page_text(y++, 1, line, 0xFFFFFFFFu);
	snprintf(line, sizeof(line), "not sent %lu (%d)",
		 (unsigned long)z->not_sent, z->send_error);
	page_text(y++, 1, line, 0xFFFFFFFFu);
	snprintf(line, sizeof(line), "target %d, %d near, ev %lu",
		 g_target, targets_near(z), (unsigned long)z->events);
	page_text(y++, 1, line, 0xFFFFFFFFu);
}

/* the tab shown on the bottom screen, and the tab row under it */
static void draw_tab(struct xi_zone *z, const float *me, int zone, int fps,
		     int walk_ms, int cx, int cy, int room, const char *near)
{
	const char *hint = "A act  B+</> target  START menu";
	/* an event's line is the top screen's; its questions are asked here */
	bool asked = dialog_open() &&
		     (!dialog_reading() || dialog_item_shown());

	mapview_show(tab_shown() == TAB_MAP && !chat_typing() && !asked &&
		     !death_open() && !shop_open() && !command_open());
	if (mapview_shown()) {
		mapview_draw(zone, z ? z->pos : me, z);
		return;
	}
	/* the menu has the party's rows as well */
	page_set_tall(tab_shown() == TAB_MENU && !chat_typing() && !asked &&
		      !death_open() && !shop_open() && !command_open() &&
		      !dialog_typing() && !group_typing() && !ask_typing());
	/* the keyboard has the whole screen */
	if (chat_typing()) {
		chat_draw();
		return;
	}
	if (dialog_typing()) {
		dialog_draw();
		return;
	}
	if (group_typing()) {
		group_draw(z);
		return;
	}
	if (ask_typing()) {
		ask_draw();
		return;
	}
	page_clear(TAB_Y, TAB_Y + TAB_ROWS);
	if (asked || death_open() || shop_open() || command_open()) {
		if (asked)
			dialog_draw();
		else if (death_open())
			death_draw();
		else if (shop_open())
			shop_draw();
		else
			command_draw();
		party_draw(z);
		tabs_draw(NULL);
		return;
	}
	switch (tab_shown()) {
	case TAB_LOG:
		chat_draw();
		break;
	case TAB_MENU:
		menu_draw();
		hint = NULL;
		break;
	case TAB_PARTY:
		group_tab_draw(z && z->logged_in ? z : NULL);
		hint = "Touch the list to act";
		break;
	default:
		draw_info(z, fps, walk_ms, cx, cy, room, near);
		break;
	}
	if (!page_tall)
		party_draw(z);
	tabs_draw(dialog_reading() ? "A next" : hint);
}

/* the name over entity i's head, NULL for none */
static const char *tag_name(const struct xi_zone *z, int i)
{
	const struct xi_entity *e = &z->entity[i];
	const char *npc = e->is_player ? NULL : npc_name(e->id);

	if (i == z->self_index)
		return name_of(e->id);
	if (npc && npc[0])
		return npc;
	return e->name[0] ? e->name : NULL;
}

struct tag {
	int i, x, y, depth;
	float far;
};

/*
 * The seconds until the next of our effects with this icon ends, or -1
 * with no end; used marks the timers taken, as one effect may be on twice
 */
static int effect_left(const struct xi_zone *z, uint16_t icon, uint32_t *used)
{
	uint64_t now = xi_ms();
	int j;

	for (j = 0; j < XI_EFFECTS; j++) {
		if (z->effect_icon[j] != icon || *used & 1u << j)
			continue;
		*used |= 1u << j;
		if (!z->effect_end[j])
			return -1;
		return z->effect_end[j] > now ?
			       (int)((z->effect_end[j] - now + 999) / 1000) :
			       0;
	}
	return -1;
}

static void effects_show(const struct xi_zone *z)
{
	uint16_t effect[HUD_EFFECTS];
	int left[HUD_EFFECTS];
	uint32_t used = 0;
	int i, n = 0;

	for (i = 0; i < XI_EFFECTS && n < HUD_EFFECTS; i++) {
		uint16_t e = z->effects[i];

		if (!e || e == 0xFF)
			continue;
		effect[n] = e;
		left[n++] = effect_left(z, e, &used);
	}
	hud_effects(effect, left, n);
}

/*
 * The names over heads, the target's first with its HP, then the nearest
 * others' that Config shows, and the target's arrow
 */
static void tags_online(const struct xi_zone *z)
{
	static const float nowhere[3];
	const float *me = z->self_index < XI_ENTITIES ?
				  z->entity[z->self_index].pos :
				  nowhere;
	struct tag tag[HUD_LABELS];
	int first = 0, n, i, j, k, x, y, hpp, depth;
	int32_t at[3];

	if (g_target >= 0 && nametag_shown(z, g_target, g_target) &&
	    tag_name(z, g_target)) {
		to_fixed(z->entity[g_target].pos, at);
		if (npc_head(z->entity[g_target].id, &x, &y, &depth) ||
		    npc_at(at, &x, &y, &depth))
			tag[first++] = (struct tag){ g_target, x, y, depth, 0 };
	}
	/* the nearest others, in tag[first] to tag[n - 1] */
	for (j = 0, n = first; j < nnear; j++) {
		const struct xi_entity *e = &z->entity[near_list[j]];
		float dx, dz, far;

		i = near_list[j];
		if (!e->seen || e->hidden || i == g_target)
			continue;
		dx = e->pos[0] - me[0];
		dz = e->pos[2] - me[2];
		far = dx * dx + dz * dz;
		if ((n == HUD_LABELS && far >= tag[n - 1].far) ||
		    !nametag_shown(z, i, g_target) || !tag_name(z, i) ||
		    !npc_head(e->id, &x, &y, &depth))
			continue;
		if (n < HUD_LABELS)
			n++;
		for (k = n - 1; k > first && tag[k - 1].far > far; k--)
			tag[k] = tag[k - 1];
		tag[k] = (struct tag){ i, x, y, depth, far };
	}
	for (k = n; k < HUD_LABELS; k++)
		hud_label(k, NULL, 0, 0, 0, 0);
	for (k = 0; k < n; k++) {
		const struct xi_entity *e = &z->entity[tag[k].i];

		hpp = k < first && (e->monster || e->is_player) ? e->hpp : -1;
		hud_label(k, tag_name(z, tag[k].i), hpp, tag[k].x, tag[k].y,
			  tag[k].depth);
	}
	x = first ? tag[0].x : 0;
	y = first ? tag[0].y : 0;
	if (g_target >= 0 && z->entity[g_target].seen && !first) {
		to_fixed(z->entity[g_target].pos, at);
		if (!npc_head(z->entity[g_target].id, &x, &y, &depth) &&
		    !npc_at(at, &x, &y, &depth))
			x = y = -100;
	}
	hud_mark(g_target >= 0 && z->entity[g_target].seen, x, y, first,
		 camera_locked());
}

/* the cross bar's layer (crossbar_layer()) while L or R is held */
static void hud_online(const struct xi_zone *z, int layer)
{
	sub = 2;
	crossbar_draw(z, layer);
	sub = 3;
	effects_show(z);
}

/* a made-up name over the player, for the offline viewer */
static void tags_sample(void)
{
	hud_label(0, "Brunhilde", 100, SCREEN_WIDTH / 2, 70,
		  map3d_player_depth());
	hud_mark(true, SCREEN_WIDTH / 2, 70, true, false);
}

/* the HUD with made-up values, to see it in the offline viewer */
static void hud_sample(int layer, int frames)
{
	static const struct hud_slot slot[2][HB_SLOTS] = {
		{ { "Cure", HB_MAGIC, true },
		  { "Fire", HB_MAGIC, true },
		  { "Provoke", HB_ABILITY, false },
		  { "Berserk", HB_ABILITY, true },
		  { "Warcry", HB_ABILITY, true } },
		{ { "Fast Blade", HB_SKILL, true },
		  { "Potion", HB_ITEM, true },
		  { NULL, HB_EMPTY, false },
		  { "Pull", HB_MACRO, true },
		  { "Meditate", HB_ABILITY, false } },
	};
	static const char *const npc =
		"Welcome to my shop. The airship is late, so stock is low.";

	static const uint16_t effect[] = { 40, 43, 251 };
	const int left[] = { -1, 59 - frames / 60 % 60, -1 };

	hud_cast("Cure II", frames % 120 * 100 / 120);
	hud_effects(effect, left, 3);
	hud_bar(slot, layer ? (layer - 1) % 2 + 1 : 0);
	if (frames % 1800 == 1) {
		hud_say("Brunhilde", npc);
		chat_line(0, "Brunhilde: Welcome to my shop.");
	} else if (frames % 1800 == 900) {
		hud_note("Tell", "Cid>> The airship is ready.");
		chat_line(3, "Cid>> The airship is ready.");
	}
}

/* A step of the zoom toward its mark, a sixth of the way each frame. */
static int zoom_toward(int zoom, int mark)
{
	int step = (mark - zoom) / 6;

	if (!step)
		return mark;
	return zoom + step;
}

static bool sign_in_page(const char *why)
{
	bool ok;

	signing_in = true;
	ok = signin_run(why);
	signing_in = false;
	return ok;
}

/*
 * The zone ended (the link or the server went away): sign in again a few
 * times, then ask on the sign-in page. False when neither worked.
 */
#define RECONNECTS 4
static bool reconnect(void)
{
	/* nothing feeds the streams while the sign-in blocks */
	music_play(0);
	sound_silence();
	for (int i = 1; i <= RECONNECTS; i++) {
		page_say("Connection lost: %s", net_error());
		page_say("Signing in again (%d of %d)...", i, RECONNECTS);
		log_line("signing in again (%d of %d)\n", i, RECONNECTS);
		if (net_start())
			return true;
		for (int k = 0; k < 180; k++)
			cothread_yield_irq(IRQ_VBLANK);
	}
	return sign_in_page("Connection lost");
}

/*
 * The zone to play in on a server, or NULL for the viewer with no server.
 * A single profile signs in at once, unless SELECT is held or it fails;
 * otherwise the page asks. settings.txt's login=0 skips all of it.
 */
static struct xi_zone *go_online(void)
{
	bool tried = false;

	if (!strcmp(settings_get("login", "1"), "0"))
		return NULL;
	scanKeys();
	if (!(keysHeld() & KEY_SELECT) && signin_saved(&tried))
		return net_zone();
	return signin_run(tried ? "Could not play online" : NULL) ? net_zone() :
								    NULL;
}

int main(void)
{
	struct xi_zone *z = NULL;
	int x, y, cx, cy, vx, vy, depth, frames = 0, fps = 0, shown = 0;
	int room = 0;
	int zoom = 256, zone = 0, seconds = 0;
	uint32_t changes = 0, moved = 0;
	bool housed = false;
	/* the server has put us somewhere */
	bool placed = false;
	/* the Mog House room open, or 0 */
	int house = 0;
	bool turned = false;
	/* the character the offline viewer walks, in yalms */
	float me[3] = { start[0] / 256.0f + OFFLINE_ASIDE, start[1] / 256.0f,
			start[2] / 256.0f },
	      me_yaw = 0;
	uint64_t now = xi_ms(), before, second = now, walk_ms = 0;
	float dt, went = 0;
	char art[64];

	lid_init();
	setup_video();
	hud_init();
	page_say("XI DS");
	if (!nitroFSInit(NULL))
		stop("NitroFS did not start");
	page_say("data in %s", data_dir());
	snprintf(art, sizeof(art), "%s/ui.bin", data_dir());
	page_art(art);
	hud_art();
	battle_init();
	icons_init();
	dialog_init();
	crossbar_init();
	weather_init();
	music_init();
	z = go_online();
	if (z) {
		npc_show_listed(false);
		npc_ghost(z->login->character);
	} else {
		int32_t place[3];

		/* settings.txt's zone=, to try a zone with no server */
		zone = atoi(settings_get("zone", "0"));
		if (zone <= 0)
			zone = OFFLINE_ZONE;
		open_zone(zone, 0);
		music_play(OFFLINE_MUSIC);
		npc_ghost(OFFLINE_SELF);
		/*
		 * by the first listed NPC where the map is drawn, else where
		 * the 3D map says to stand
		 */
		for (int k = 0; zone != OFFLINE_ZONE; k++) {
			if (!npc_listed_place(k, place)) {
				if (!map_start(place))
					break;
			} else if (!map_drawn_at(place)) {
				continue;
			}
			for (int i = 0; i < 3; i++)
				me[i] = place[i] / 256.0f;
			me[0] += OFFLINE_ASIDE;
			break;
		}
		/* settings.txt's pos=x,y,z, in yalms, to try a place */
		sscanf(settings_get("pos", ""), "%f,%f,%f", &me[0], &me[1],
		       &me[2]);
		/* and yaw=degrees, to look from there one way */
		if (*settings_get("yaw", ""))
			map3d_set_yaw(atof(settings_get("yaw", "")));
	}
	map_project(start, &cx, &cy, &depth);
	irqSet(IRQ_VBLANK, watch);
	irqEnable(IRQ_VBLANK);

	for (;;) {
		uint32_t held, down;
		int layer;
		bool tapped, free_keys;
		touchPosition touch = { 0 };
		bool changed, was_typing;
		const char *near;
		int32_t at[3];

		loops++;
		step_to(STEP_INPUT);
		steps_frames++;
		gear_frame();
		before = now;
		now = xi_ms();
		if (now - before > LONG_MS)
			long_frames++;
		if (now - before > frame_most)
			frame_most = (uint32_t)(now - before);
		/* a stall, as a chunk loads, is not a leap */
		if (now - before > 100)
			before = now - 100;
		if (now - second >= 1000) {
			fps = shown;
			shown = 0;
			second = now;
			sky_now(z);
			if (++seconds % 10 == 0) {
				log_line(
					"%d fps, %d KB free, %d in one piece\n",
					fps, total_free_kb(),
					largest_free_kb());
				log_steps();
				log_parts();
				log_keys(z);
				log_flush();
			}
		}
		shown++;
		dt = (float)(now - before) / 1000;
		went = 0;
		scanKeys();
		held = keysHeld();
		down = keysDown();
		presses += down != 0;
		if (down & KEY_TOUCH)
			touchRead(&touch);
		/* an event or a Raise offer takes the screen from the keys */
		if (chat_typing() &&
		    (dialog_open() || death_open() || shop_open()))
			chat_close();
		if (dialog_open() || death_open() || shop_open())
			group_type_end();
		if (dialog_open() || death_open())
			ask_close();
		was_typing = chat_typing();
		if (!chat_typing() && !dialog_typing() && !group_typing() &&
		    !ask_typing())
			tabs_input(down, touch.px, touch.py);
		/* the last row of the map's screen is still the tabs' */
		if (mapview_shown() && down & KEY_TOUCH &&
		    touch.py < SCREEN_HEIGHT - 8)
			mapview_zoom();
		free_keys = !chat_typing() && !dialog_open() && !death_open() &&
			    !shop_open() && !menu_open() && !command_open();
		tapped = y_tap(held, down, keysUp(), free_keys);
		if (free_keys && down & KEY_X && z && z->logged_in &&
		    !(held & (KEY_L | KEY_R | KEY_Y | KEY_B)))
			target_party_step(z, 1);
		/* a scene, a page or a keyboard keeps START from the menu */
		if (dialog_open() || death_open() || shop_open() ||
		    command_open() || cutscene_running() || chat_typing() ||
		    group_typing() || ask_typing())
			down &= ~KEY_START;
		down = dialog_input(down, touch.px, touch.py);
		if (!chat_typing() && !dialog_open())
			down = death_input(down);
		/* a fish on the line has its buttons before the pages */
		if (z && z->logged_in)
			down = fishing_poll(z, down);
		if (!chat_typing() && !dialog_open() && !death_open())
			down = shop_input(down, touch.px, touch.py);
		if (!chat_typing() && !dialog_open() && !death_open() &&
		    !shop_open())
			down = command_input(down, touch.py);
		if (!chat_typing() && !dialog_open() && !death_open() &&
		    !shop_open() && !command_open())
			down = menu_input(z && z->logged_in ? z : NULL, down,
					  held, touch.px, touch.py);
		/* A moves a system message on, or takes it off */
		if (down & KEY_A && !chat_typing() && !dialog_open() &&
		    !death_open() && !shop_open() && !command_open() &&
		    !menu_open() && hud_say_next())
			down &= ~KEY_A;
		/* a touch on the Party tab's list opens its page */
		if (down & KEY_TOUCH && tab_shown() == TAB_PARTY && z &&
		    z->logged_in && !chat_typing() && !dialog_open() &&
		    !death_open() && !shop_open() && touch.py / 8 >= TAB_Y &&
		    touch.py / 8 < TAB_Y + TAB_ROWS) {
			menu_group(z, GROUP_PARTY);
			down &= ~KEY_TOUCH;
		}
		if (menu_open() || dialog_open() || death_open() ||
		    shop_open() || command_open() || cutscene_running()) {
			held &= ~(KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT);
			/* a tell begun from a page types with touches */
			if (!was_typing || !chat_typing())
				down &= ~KEY_TOUCH;
			b_ours = b_used = false;
		} else if (chat_typing()) {
			b_ours = b_used = false;
		} else if (camera_keys(z, &held, &down, keysUp(), dt)) {
			turned = true;
		}
		photo_keys(&held, &down);
		/* a line out or a synthesis holds us where we are */
		if (z && z->logged_in && (fishing_busy(z) || craft_busy(z)))
			held &= ~(KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT);
		/* with L or R held the D-pad is the cross bar's, not walking */
		if (held & (KEY_L | KEY_R))
			held &= ~(KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT);
		layer = 0;
		if (tapped) {
			static uint64_t last_tap;
			uint64_t now = xi_ms();

			if (last_tap && now - last_tap < DOUBLE_TAP_MS) {
				/* a second tap: the map, or back to the log */
				tab_show(tab_shown() == TAB_MAP ? TAB_LOG :
								  TAB_MAP);
				last_tap = 0;
			} else {
				last_tap = now;
			}
		}
		switch (chat_button(down, touch.px, touch.py)) {
		case CHAT_L3:
			button_l3(z);
			down &= ~KEY_TOUCH;
			break;
		case CHAT_R3:
			camera_set_first(!camera_first());
			down &= ~KEY_TOUCH;
			break;
		case CHAT_BAR:
			crossbar_toggle();
			down &= ~KEY_TOUCH;
			break;
		case CHAT_ROW:
			down &= ~KEY_TOUCH;
			break;
		}
		if (!chat_typing() && !group_typing() && !ask_typing())
			layer = battle_input(
				z && z->logged_in && !cutscene_running() ? z :
									   NULL,
				down, held);
		chat_input(z, down, touch.px, touch.py);
		{
			const uint32_t other = KEY_Y | KEY_B | KEY_L | KEY_R;
			bool blocked =
				menu_open() || dialog_open() || death_open() ||
				shop_open() || command_open() ||
				cutscene_running() || chat_typing() ||
				(z && z->logged_in &&
				 (fishing_busy(z) || craft_busy(z)));

			if (autorun(keysHeld() & other ? 0 : down, blocked))
				held |= KEY_UP;
		}
		if (z) {
			/* a shut lid leaves the game, as nobody is playing */
			if (lid_watch() && z->logged_in) {
				follow_stop();
				autorun(0, true);
				held = 0;
				/*
				 * asking again cancels a countdown, so only
				 * well after the server's would have ended
				 */
				if (!logout_at ||
				    xi_ms() - logout_at >= LOGOUT_MS * 3 / 2) {
					xi_zone_logout(z);
					logout_at = xi_ms();
					log_line("lid shut: logging out\n");
				}
			}
			if (shop_logout_asked())
				log_out(z);
			step_to(STEP_NET);
			logout_watch(z);
			if (!net_poll()) {
				logout_at = 0;
				/* the map hides the text pages below */
				mapview_show(false);
				/* no signing in again until someone is there */
				lid_wait();
				/* a logout goes to the sign-in page, not on */
				if (z->logged_out) {
					music_play(0);
					sound_silence();
					if (!sign_in_page("Logged out"))
						stop("Logged out");
				} else if (!reconnect()) {
					stop("The zone ended");
				}
				npc_show_listed(false);
				npc_ghost(z->login->character);
				zone = 0;
				changes = moved = 0;
				house = 0;
				housed = false;
				continue;
			}
			step_to(STEP_ZONE);
			/* a room with no map of its own leaves the town's */
			int inside = !z->in_mog_house	    ? 0 :
				     z->mog_room == house   ? house :
				     house_has(z->mog_room) ? z->mog_room :
							      0;

			if (z->zone && (z->zone != zone || inside != house)) {
				if (z->zone != zone)
					cutscene_reset();
				zone = z->zone;
				house = inside;
				open_zone(zone, house);
			}
			/* a new zone, or a place the server put us in it */
			if (z->changes != changes || z->moved != moved) {
				if (z->changes != changes) {
					entities_all(z);
					loading_begin(0);
					shop_close();
					group_close();
					craft_close();
					fishing_reset();
					g_target = -1;
					g_engaged = 0;
				}
				changes = z->changes;
				moved = z->moved;
				lines_arrived();
				placed = true;
			}
			/* told once the login that says so has come */
			if (z->logged_in && z->in_mog_house != housed) {
				housed = z->in_mog_house;
				if (housed)
					chat_line(0, "Leave: Menu, Config.");
			}
			if (z->logged_in) {
				uint64_t t = xi_ms();

				step_to(STEP_WALK);
				entities_frame(z);
				/* a scene can put us under the floor */
				if (placed && !cutscene_running()) {
					move_unsink(z->pos);
					placed = false;
				}
				went = walk(z, held, dt);
				/* walking cancels the server's countdown */
				if (went > 0)
					logout_at = 0;
				walk_ms = xi_ms() - t;
				doors_tick(z, dt, z->pos);
				step_to(STEP_EVENTS);
				/* an event's mark is no zone line crossed */
				if (!cutscene_running() && !house)
					lines_check(z);
				chat_poll(z);
				records_poll(z);
				battle_poll(z);
				command_poll(z);
				dialog_poll(z);
				cutscene_poll(z, dt);
				death_poll(z);
				shop_poll(z);
				menu_moogle(z);
				craft_poll(z);
				if (group_poll(z) && !chat_typing() &&
				    !dialog_open() && !death_open() &&
				    !shop_open())
					menu_group(z, GROUP_CHECK);
				macro_tick(z);
				music_pick(z, death_open());
			}
			step_to(STEP_EYE);
			to_fixed(z->pos, at);
			map_player(at);
			step_to(STEP_CHARS);
			map_project(at, &cx, &cy, &depth);
			add_characters(z, dt > 0 ? went / dt : 0, dt);
			step_to(STEP_CAMERA);
			room = room_for(at);
			/* the camera follows us as the settings say */
			if (turned)
				camera_snap(cx, cy);
			turned = false;
			camera_follow(cx, cy, went > 0, dt, &vx, &vy);
		} else {
			/* the steps as online's: walking, then placing */
			step_to(STEP_WALK);
			went = walk_at(me, &me_yaw, OFFLINE_SPEED, held, dt);
			doors_tick(NULL, dt, me);
			step_to(STEP_EYE);
			to_fixed(me, at);
			map_player(at);
			step_to(STEP_CHARS);
			map_project(at, &cx, &cy, &depth);
			add_offline_self(me, me_yaw, dt > 0 ? went / dt : 0,
					 dt);
			step_to(STEP_CAMERA);
			room = room_for(at);
			if (turned)
				camera_snap(cx, cy);
			turned = false;
			camera_follow(cx, cy, went > 0, dt, &vx, &vy);
		}

		if (!lock_on_target(z, went > 0) && map_is_3d() &&
		    camera_follows() && went > 0)
			follow(z ? z->yaw : me_yaw, dt);
		changed = map_show_room(room);
		zoom = zoom_toward(zoom, room ? INDOOR_ZOOM : 256);
		if (room && dark < 12)
			dark++;
		else if (!room && dark > 0)
			dark--;
		x = vx - (SCREEN_WIDTH << 7) / zoom;
		y = vy - (SCREEN_HEIGHT << 7) / zoom;
		if (map_is_3d()) {
			/* the screen is the camera's */
			x = y = 0;
			zoom = 256;
			step_to(STEP_TURN);
			npc_turned();
		}
		view.x = x;
		view.y = y;
		view.zoom = zoom;
		step_to(STEP_VIEW);
		changed |= map_view(x, y, zoom);
		step_to(STEP_DOORS);
		doors_draw();
		house_draw(z);
		ships_draw(z);
		step_to(STEP_NPC);
		npc_draw(x, y, zoom, changed);
		if (!z)
			demo_effects(at);
		step_to(STEP_FX);
		fx_draw(z && z->logged_in ? z : NULL, x, y);
		if (z)
			tags_online(z);
		else
			tags_sample();
		step_to(STEP_MAP);
		map_flush();
		step_to(STEP_HUD);
		sub = 1;
		if (z)
			hud_online(z, layer);
		else
			hud_sample(layer, frames);
		sub = 4;
		if (!(frames & 3) && (!z || z->logged_in))
			radar_draw(z, z ? z->pos : me, zone, vana_seconds(z),
				   sky_weather);
		sub = 5;
		hud_hide(ev_hud_hidden() || photo_active());
		hud_draw();
		weather_frame(sky_weather,
			      map_is_3d() && !house && !room &&
				      !loading_shown() && !photo_active() &&
				      !roofed(z ? z->pos : me, frames));
		sub = 0;

		frames++;
		loading_tick(zone && (!z || z->logged_in) && map_ready());
		if (loading_shown()) {
			/* the loading screen has the tab's place */
		} else if (keysDown() || g_tab_dirty || !(frames & 15)) {
			g_tab_dirty = 0;
			uint64_t began = systemCounterGetTicks();
			uint32_t keys = keysDown();

			step_to(STEP_TAB);
			near = npc_near(cx, cy, 24);
			draw_tab(z, me, zone, fps, (int)walk_ms, cx, cy, room,
				 near);
			tab_slow(began, keys, frames);
		}
		step_to(STEP_LOAD);
		map_work();
		gallery_work();
		if (!heapguard_check())
			stop("Heap guard: a block was broken. See log.txt");
		step_to(STEP_IDLE);
		cothread_yield_irq(IRQ_VBLANK);
		step_to(STEP_VBLANK);
		if (!gallery_vblank(menu_open() && !loading_shown() &&
				    !dialog_open() && !death_open() &&
				    !shop_open() && !command_open() &&
				    !cutscene_running())) {
			npc_vblank();
			fx_vblank();
			hud_labels_vblank();
			photo_vblank();
		}
		map_vblank();
		hud_vblank();
		shade_vblank();
		bright_vblank();
		oamUpdate(&oamMain);
		step_to(STEP_MUSIC);
		music_frame();
		step_to(STEP_SOUND);
		sound_frame(z && z->logged_in ? z : NULL);
	}
}
