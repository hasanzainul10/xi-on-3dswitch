// SPDX-License-Identifier: MIT
/*
 * A viewer for one zone: the map, its roofs and its NPCs. The D-pad
 * moves the view (B held moves it faster). The cross in the middle of
 * the screen stands in for the player: the roof over it is hidden.
 *
 * With a login file (net.h) it plays on the server instead: the view
 * follows our character, the D-pad walks, and other players show.
 */
#include <math.h>
#include <stdio.h>
#include <sys/param.h>

#include <filesystem.h>
#include <nds.h>

#include "../../3ds/walk.h"
#include "gear.h"
#include "map.h"
#include "move.h"
#include "net.h"
#include "npc.h"

#define ZONE_ID 235
#define ZONE "nitro:/maps/235"
/* the zoom (256 for 1) in a room: 512 is twice as close */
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
	consoleInit(NULL, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false,
		    true);
}

static void stop(const char *why)
{
	printf("%s\n", why);
	for (;;)
		cothread_yield_irq(IRQ_VBLANK);
}

static void draw_cross(void)
{
	/* the cross is an 8 x 8 sprite in the last OAM entry and slot */
	static const uint32_t cross[8] = {
		0x00010000, 0x00010000, 0x00010000, 0x11101110,
		0x00010000, 0x00010000, 0x00010000, 0x00000000,
	};
	uint16_t *gfx = SPRITE_GFX + 15 * 2048;
	int i;

	for (i = 0; i < 8; i++) {
		gfx[2 * i] = cross[i] & 0xFFFF;
		gfx[2 * i + 1] = cross[i] >> 16;
	}
	SPRITE_PALETTE[15 * 16 + 1] = RGB15(31, 31, 31);
	oamSet(&oamMain, SPRITE_COUNT - 1, SCREEN_WIDTH / 2 - 4,
	       SCREEN_HEIGHT / 2 - 3, 0, 15, SpriteSize_8x8,
	       SpriteColorFormat_16Color, gfx, -1, false, false, false, false,
	       false);
}

/* moves the view, by the D-pad, in viewer mode */
static void scroll(uint32_t held, int *x, int *y)
{
	int step = held & KEY_B ? 6 : 2;

	if (held & KEY_LEFT)
		*x -= step;
	if (held & KEY_RIGHT)
		*x += step;
	if (held & KEY_UP)
		*y -= step;
	if (held & KEY_DOWN)
		*y += step;
}

/*
 * Walks our character by the D-pad, along the screen: right is the
 * map's right, and up is away from the camera along the ground. How
 * far it went, in yalms.
 */
static float walk(struct xi_zone *z, uint32_t held, float dt)
{
	/* the server's speed is in tenths of a yalm a second */
	const float step = (z->speed ? z->speed : 40) * 0.1f * dt;
	const float half = 0.70710678f;
	float sx = 0, sy = 0, mx, mz, x = z->pos[0], w = z->pos[2];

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
	/* the camera turns 45 degrees: right (1, -1), ahead (1, 1), halved */
	mx = (sx + sy) * half * step;
	mz = (sy - sx) * half * step;
	move_step(z->pos, mx, mz);
	z->yaw = atan2f(-mz, mx);
	return hypotf(z->pos[0] - x, z->pos[2] - w);
}

/*
 * A character's motion for going pace yalms a second, and its phase
 * (0 to 1) moved on by dt seconds. base is its motion speed base.
 */
static int gait(float pace, int base, int sprite, float dt, float *phase)
{
	float rate;
	int motion, ms;

	if (pace < 0.05f) {
		*phase = 0;
		return NPC_IDLE;
	}
	motion = walk_walks(pace, base, &rate) ? NPC_WALK : NPC_RUN;
	ms = npc_cycle_ms(sprite, motion);
	if (ms)
		*phase = fmodf(*phase + dt * 1000 * rate / ms, 1.0f);
	return motion;
}

static void to_fixed(const float pos[3], int32_t out[3])
{
	for (int i = 0; i < 3; i++)
		out[i] = (int32_t)(pos[i] * 256);
}

/*
 * A player's race, face and armour, or NULL. NPCs have whole sprites of
 * their own, drawn for their Look.
 */
static const struct gear_look *look_of(const struct xi_entity *e,
				       struct gear_look *look)
{
	int i;

	if (!e->seen || e->kind != XI_PLAYER)
		return NULL;
	look->race = e->race;
	look->face = e->look[0];
	for (i = 0; i < 5; i++)
		look->armour[i] = e->look[i + 1];
	return look;
}

/*
 * Puts us and the characters the server tells of among the sprites: its
 * players, and NPCs dressed as players. pace is how fast we went this
 * frame, in yalms a second. The others are drawn between the places the
 * server gives (walk.c).
 */
static void add_characters(const struct xi_zone *z, float pace, float dt)
{
	static float phases[XI_ENTITIES], our_phase;
	struct gear_look look;
	int32_t at[3];
	int i, motion, sprite;

	to_fixed(z->pos, at);
	sprite = npc_sprite(net_race(), NULL);
	motion = gait(pace, z->speed_base, sprite, dt, &our_phase);
	npc_add(z->login->character, at, z->yaw, sprite,
		z->self_index < XI_ENTITIES ?
			look_of(&z->entity[z->self_index], &look) :
			NULL,
		motion, (uint16_t)(our_phase * 65535), NULL);
	for (i = 0; i < XI_ENTITIES; i++) {
		const struct xi_entity *e = &z->entity[i];
		float place[3], their_pace;

		if ((e->kind != XI_PLAYER && e->kind != XI_DRESSED) ||
		    !e->seen || e->hidden || e->id == z->login->character)
			continue;
		/* the sprite, for when the Look's layers are not all there */
		sprite = npc_sprite(e->race,
				    e->kind == XI_DRESSED ? e->look : NULL);
		walk_step(i, e->pos[0], e->pos[2], xi_ms(), place, &their_pace);
		place[2] = place[1];
		place[1] = e->pos[1];
		to_fixed(place, at);
		motion =
			gait(their_pace, e->speed_base, sprite, dt, &phases[i]);
		npc_add(e->id, at, e->yaw, sprite, look_of(e, &look), motion,
			(uint16_t)(phases[i] * 65535), e->name);
	}
}

/*
 * The room we are in: a roof with walls round us. Trees and ledges are
 * roofs too, but they stay, and the player's ghost shows through them.
 * The room's roof stays hidden until we have been off it, with no walls
 * round us, for a while: by a wall, the roof pixel at our feet can be
 * another. Walls are looked for a few times a second, and only online,
 * where our place in the world is known.
 */
static struct {
	bool in;
	int roof, other, frames;
} room;

/* The roof to hide: the room's, or none. */
static int roof_for(const struct xi_zone *z, int cx, int cy, int frames)
{
	int r = map_roof_at(cx, cy);
	bool look = !(frames & 7);

	if (!z || !room.in) {
		room.in = z && r && look && move_enclosed(z->pos);
		room.roof = r;
		room.frames = 0;
		return room.in ? r : 0;
	}
	if (r == room.roof) {
		room.frames = 0;
		return r;
	}
	if (r != room.other)
		room.frames = 0;
	room.other = r;
	room.frames++;
	/* half a second on another roof is the room next door */
	if (r && room.frames >= 32)
		room.roof = r;
	else if (look && room.frames >= 16 && !move_enclosed(z->pos))
		room.in = false;
	return room.in ? room.roof : 0;
}

/* How dark it is outside the room, 0 to 16, and the room on screen. */
static struct {
	int dark;
	int box[4];
} shade;

/* Darkens all but the room we are in, so it stands alone like a stage. */
static void shade_room(int x, int y, int zoom)
{
	int box[4], i;
	bool lit = room.in && map_roof_box(box);

	if (lit) {
		for (i = 0; i < 4; i++) {
			int at = ((box[i] - (i & 1 ? y : x)) * zoom >> 8) +
				 (i < 2 ? -8 : 8);
			int most = i & 1 ? SCREEN_HEIGHT : SCREEN_WIDTH - 1;

			shade.box[i] = MIN(MAX(at, 0), most);
		}
	}
	if (lit && shade.dark < 10)
		shade.dark++;
	else if (!lit && shade.dark > 0)
		shade.dark--;
}

/*
 * Writes the shading to the hardware in the vertical blank. The
 * player's ghost (npc.h) is blended over the map's two layers.
 */
static void shade_vblank(void)
{
	REG_BLDALPHA = BLDALPHA_EVA(8) | BLDALPHA_EVB(8);
	if (!shade.dark) {
		REG_DISPCNT &= ~DISPLAY_WIN0_ON;
		REG_BLDCNT = BLEND_ALPHA | BLEND_DST_BG2 | BLEND_DST_BG3;
		return;
	}
	WIN0_X0 = shade.box[0];
	WIN0_Y0 = shade.box[1];
	WIN0_X1 = shade.box[2];
	WIN0_Y1 = shade.box[3];
	/* layers 2 and 3 and sprites everywhere, darkened outside only */
	REG_WININ = 0x1C;
	REG_WINOUT = 0x3C;
	REG_DISPCNT |= DISPLAY_WIN0_ON;
	REG_BLDCNT = BLEND_FADE_BLACK | BLEND_SRC_BG2 | BLEND_SRC_BG3 |
		     BLEND_SRC_SPRITE | BLEND_SRC_BACKDROP | BLEND_DST_BG2 |
		     BLEND_DST_BG3;
	REG_BLDY = BLDY_EVY(shade.dark);
}

/* A step of the zoom toward its mark, a sixth of the way each frame. */
static int zoom_toward(int zoom, int mark)
{
	int step = (mark - zoom) / 6;

	if (!step)
		return mark;
	return zoom + step;
}

int main(void)
{
	struct xi_zone *z = NULL;
	int x, y, cx, cy, depth, frames = 0, fps = 0, shown = 0;
	int zoom = 256;
	uint64_t now = xi_ms(), before, second = now, walk_ms = 0;
	float dt, went = 0;

	setup_video();
	printf("XI DS\n");
	if (!nitroFSInit(NULL))
		stop("NitroFS did not start");
	if (map_open(ZONE))
		stop("no map in " ZONE);
	gear_open("nitro:");
	if (npc_open(ZONE))
		printf("no NPCs in " ZONE "\n");
	if (!move_open(ZONE_ID))
		printf("no collision in zones/%d.col\n", ZONE_ID);
	if (net_configured()) {
		z = net_start();
		if (!z)
			stop("Could not play online");
		npc_show_listed(false);
		npc_ghost(z->login->character);
	}
	map_project(start, &cx, &cy, &depth);

	for (;;) {
		uint32_t held;
		bool changed;
		const char *near;

		before = now;
		now = xi_ms();
		/* a stall, as a chunk loads, is not a leap */
		if (now - before > 100)
			before = now - 100;
		if (now - second >= 1000) {
			fps = shown;
			shown = 0;
			second = now;
		}
		shown++;
		dt = (float)(now - before) / 1000;
		went = 0;
		scanKeys();
		held = keysHeld();
		if (z) {
			int32_t at[3];

			if (keysDown() & KEY_START)
				xi_zone_logout(z);
			if (!net_poll())
				stop("The zone ended");
			if (z->logged_in) {
				uint64_t t = xi_ms();

				went = walk(z, held, dt);
				walk_ms = xi_ms() - t;
			}
			to_fixed(z->pos, at);
			map_project(at, &cx, &cy, &depth);
			add_characters(z, dt > 0 ? went / dt : 0, dt);
		} else {
			scroll(held, &cx, &cy);
		}

		changed = map_hide_roof(roof_for(z, cx, cy, frames));
		zoom = zoom_toward(zoom, room.in ? INDOOR_ZOOM : 256);
		x = cx - (SCREEN_WIDTH << 7) / zoom;
		y = cy - (SCREEN_HEIGHT << 7) / zoom;
		changed |= map_view(x, y, zoom);
		npc_draw(x, y, zoom, changed);
		shade_room(x, y, zoom);
		if (!z)
			draw_cross();

		if (!(++frames & 15)) {
			near = npc_near(cx, cy, 24);
			printf("\x1b[10;0H\x1b[J%d fps, walk %d ms\n", fps,
			       (int)walk_ms);
			printf("pixel %d %d  roof %d\n", cx, cy,
			       map_roof_at(cx, cy));
			printf("%s\n", near ? near : "");
			if (z) {
				printf("zone %u at %.1f %.1f %.1f\n", z->zone,
				       (double)z->pos[0], (double)z->pos[1],
				       (double)z->pos[2]);
				printf("packets %lu, %lu unread\n",
				       (unsigned long)z->received,
				       (unsigned long)z->unreadable);
				printf("recv failed %lu (%d)\n",
				       (unsigned long)z->recv_failed,
				       z->recv_error);
				printf("not sent %lu (%d)\n",
				       (unsigned long)z->not_sent,
				       z->send_error);
			}
		}
		cothread_yield_irq(IRQ_VBLANK);
		npc_vblank();
		map_vblank();
		shade_vblank();
		oamUpdate(&oamMain);
	}
}
