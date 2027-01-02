/*
 * Characters put together on the console from their race and Look
 * (gear.c), out of tools/gear3ds.py's pieces and race files.
 */
#pragma once

#include <3ds.h>
#include <citro3d.h>

/*
 * Opens tables.bin, gear.pak and race files, model.pak when it is
 * there, and the character shader; 1, or 0 with nothing done
 */
int gear_open(void);
/*
 * The tables and archives again, for another data set (datadir.h), before
 * any character is drawn: 1, or 0 when they are not there
 */
int gear_reopen(void);
/*
 * The motions a character plays: a model's, as tools/model3ds.py keeps
 * them, a player race's (tools/gear3ds.py's race files) with its battle
 * motions from its weapon's battle file. A motion a kind does not have
 * plays its idle, its first attack for another attack, its run for the
 * battle run.
 */
enum {
	GEAR_IDLE,
	GEAR_WALK,
	GEAR_RUN,
	GEAR_BATTLE,
	GEAR_ATTACK,
	GEAR_ATTACK2,
	GEAR_ATTACK3,
	GEAR_HIT,
	GEAR_DIE,
	GEAR_DEAD,
	GEAR_DRAW, /* the weapon drawn, and sheathed: a player's */
	GEAR_SHEATHE,
	GEAR_BATTLE_RUN,
	GEAR_CAST_START, /* casting: its start, while it lasts, its end */
	GEAR_CAST,
	GEAR_CAST_END,
	GEAR_REST_START, /* /sit (status 47): sitting down, sat, getting up */
	GEAR_REST,
	GEAR_REST_END,
	/* resting (/heal) and logging out, both status 33: the same three */
	GEAR_LOGOUT_START,
	GEAR_LOGOUT,
	GEAR_LOGOUT_END,
	/* synthesis: kneeling to it, while it lasts; fishing's cast */
	GEAR_SYNTH_START,
	GEAR_SYNTH,
	GEAR_FISH,
	GEAR_MOTIONS
};

/*
 * A player race's extra motions (tools/gear3ds.py's race/<race>.xe),
 * read the first time each plays: fishing's, which the client plays by
 * the fishing status from the rod's file (fh*), synthesis's end (rx2),
 * and by their names the emotes (gear_named).
 */
enum {
	GEAR_FISH_WAIT = GEAR_MOTIONS, /* held while no fish bites */
	GEAR_FISH_FIGHT, /* held while the fish is fought */
	GEAR_FISH_FIGHT2, /* the fight's other two holds */
	GEAR_FISH_FIGHT3,
	GEAR_FISH_CATCH,
	GEAR_FISH_ROD_BREAK,
	GEAR_FISH_LINE_BREAK,
	GEAR_FISH_MONSTER,
	GEAR_FISH_STOP,
	GEAR_FISH_DONE, /* held after the catch or giving up */
	GEAR_FISH_BROKEN, /* held after the rod breaks */
	GEAR_SYNTH_END, /* getting up, whatever the result */
	GEAR_NAMED
};

/*
 * The number of a player race's extra motion by its name (3 letters,
 * as "bow" or "kne"), to give gear_play: -1 when there is no room for
 * another name. Whether a race has it shows when it plays.
 */
int gear_named(const char *name);
/*
 * The number of an action an event plays (0x66) by its value and the
 * name of its scheduler, as gear_named's: read from the race's .xv
 * (tools/eventmotions3ds.py) the first time it plays
 */
int gear_action(u32 value, const char name[4]);

/*
 * make_room is called when there is too little linear memory for a new
 * kind of character: it gives up what it keeps for itself and returns 1
 * while that is on its way to being freed, 0 when it has nothing left
 */
void gear_room_hook(int (*make_room)(void));

/*
 * kept(id) is 1 for a character let go only when no other can be: us
 * and our party, trusts too
 */
void gear_kept_hook(int (*kept)(u32 id));

/*
 * Puts a character where it stands, playing a motion at rate times its
 * own speed, made for its race and Look the first time and when its Look
 * changes: id keeps it apart from the others (the server's entity
 * number). 1, or 0 when it could not be made. While its pieces are read
 * it shows as it was, or not at all, and 1 is returned. Setting off
 * (walking or running) cuts short a motion played once, but for an
 * attack or dying.
 */
int gear_set(u32 id, int race, const u16 look[9], const float at[3], float yaw,
	     int motion, float rate);
/*
 * As gear_set, for an NPC or a monster of one model (0x00E's model
 * number), from model.pak
 */
int gear_set_model(u32 id, int model, const float at[3], float yaw, int motion,
		   float rate);
/* whether evactions.pak has an action of value and name for any key */
int gear_has_action(u32 value, const char name[4]);
/* draws a character size times as large as its model; 0 as it is */
void gear_size(u32 id, float size);
/*
 * As gear_set_model, for a mount (0x00D's mount number, 0 the chocobo),
 * from mounts.pak, drawn size times as large
 */
int gear_set_mount(u32 id, int mount, const float at[3], float yaw, int motion,
		   float rate, float size);
/* How a race rides a mount (tools/mounts3ds.py) */
struct gear_seat {
	/* the mount's seat and the rider's sit point: a bone, an offset */
	int seat_bone, sit_bone;
	float seat[3], sit[3];
	/* where the rider stands from the mount, in its frame, at first */
	float off[3];
	float turn; /* the rider's yaw from the mount's, in radians */
	float size; /* how large the mount is drawn */
};

/*
 * The set of a race's motions on a mount, 0 for the chocobo's (qhi...)
 * or 1 to 7 (1hi... in the race's extra file), with its seat; -1 when
 * there is no such mount
 */
int gear_rider(int mount, int race, struct gear_seat *out);
/*
 * Where a point of a character's skeleton (a bone and an offset from it)
 * was last posed; 0 when it was not
 */
int gear_point(u32 id, int bone, const float off[3], float out[3]);
/*
 * How far its highest bone is above (or, upside down, below) its feet,
 * as last posed: 0 when it is not posed
 */
float gear_top(u32 id);
/*
 * How far round it a character's body reaches, near enough for a round
 * shadow: 0 when it is not posed
 */
float gear_width(u32 id);
/* a character that gear_draw() draws this frame */
struct gear_drawn {
	u32 id;
	float at[3], depth;
	float opaque; /* 0 to 1 */
};

/* Those nearer than far, most at the most: how many. After gear_pose() */
u32 gear_drawn(struct gear_drawn *out, u32 most, float far);

/* how far from the eye characters are drawn */
float gear_cut(void);
/*
 * Plays a motion once over the one gear_set gives (an attack, a hit,
 * dying, an emote), then goes back to it; 0 when the character has no
 * such motion. An extra motion not read yet plays when it is, if that
 * is within about a second. A hit with no motion still ends an emote.
 */
int gear_play(u32 id, int motion);
/* 1 while a motion gear_play started is still playing */
int gear_busy(u32 id);
/* ends a motion that plays once, or holds, on id */
void gear_still(u32 id);
/* the character's mouth moves for cycles of about two seconds each */
void gear_talk(u32 id, int cycles);
/* Hides a character, or shows it again */
void gear_hide(u32 id, int hidden);
/*
 * Whether id's motion plays once and stays on its last frame, rather
 * than over and over (fishing's end, as the client holds it)
 */
void gear_hold_end(u32 id, int on);
/*
 * The motion id plays now, played once or not, and how far into it (in
 * frames) in *time: -1 when id is not drawn. gear_time() puts it there.
 */
int gear_now(u32 id, float *time);
void gear_time(u32 id, float time);
/*
 * The body a Look's race gives, for gear_set: the race itself (1 to 8),
 * 9 to 11 for a child's (29 to 31); 0 for none drawn
 */
int gear_body(int race);
/*
 * A player's main hand's battle kind (tools/gear3ds.py's battle/<race>.xk:
 * 10 for none), by its race and Look; -1 when it is not known
 */
int gear_battle_kind(int race, const u16 look[9]);
/*
 * A player's ranged weapon's kind (tools/gear3ds.py's RANGED_KINDS), by
 * its race and Look; -1 when it has none or it is not known
 */
int gear_ranged_kind(int race, const u16 look[9]);
/*
 * Light added over a character, as the game's casting glow: rgb (0xRRGGBB)
 * times amount (0 to 1; 0 none)
 */
void gear_tint(u32 id, u32 rgb, float amount);
void gear_remove(u32 id);
/*
 * Where we are: short of memory, the characters farthest from it are
 * let go first, for nearer ones.
 */
void gear_focus(const float at[3]);
/*
 * Every character, and every piece, model and texture they were made of,
 * freed: at a zone change, once the GPU is done with them
 */
void gear_clear(void);
/* the battle motions' reader stopped, before the program ends */
void gear_stop(void);
/* how many models model.pak holds: 0 when it is not there */
u32 gear_models(void);
/* 0 for a model the game shows no body for, a stand-in */
int gear_model_shown(u32 number);
/* how many characters there are, and how many kinds of them */
void gear_counts(u32 *characters, u32 *kinds);
/* 1 when the character id has a body to draw */
int gear_shown(u32 id);
/* As anim_pose and anim_draw (anim.h), for these characters */
void gear_pose(const C3D_Mtx *proj, const C3D_Mtx *view, float dt);
/*
 * Characters are drawn to far times scale, but never less than
 * GEAR_ALWAYS, and in less detail past their own distances times scale.
 * lens is the view's width over the usual one: a narrow view shows
 * characters larger, so they keep their detail farther away.
 */
#define GEAR_ALWAYS 25.0f
void gear_reach(float scale, float far, float lens);
/* our own character, posed every frame however far the camera is */
void gear_self(u32 id);
/* a character and the matrix that presses it onto the ground */
struct gear_flat {
	u32 id;
	C3D_Mtx to_ground;
};

/*
 * Darkens what is behind n characters pressed flat, by dark (0 to 1) and
 * only once where they overlap, which the stencil keeps: it must be 0.
 * The depth test is the caller's. Blending is left as gear_draw()'s.
 */
void gear_draw_flat(const C3D_Mtx *proj, const C3D_Mtx *view,
		    const struct gear_flat *who, u32 n, float dark, u32 *draws,
		    u32 *tris);
/* what the characters hold of the heap, in bytes, for the log */
struct gear_heap {
	u32 frames; /* the motions' composed frames */
	u32 models; /* the models' race files, shared, with their tracks */
	u32 nmodels; /* how many race files those are */
	u32 players; /* the players' race and battle motion files */
};
void gear_heap(struct gear_heap *h);
/* the most the heap gives in one block, to 16 KB */
u32 heap_largest(void);
/* how many characters the last gear_pose() posed */
u32 gear_posed(void);
/*
 * The light gear_draw() draws in: at points toward it, strength is how
 * much brighter than colour the side facing it is, and how much darker
 * the other. colour's 1 is the textures' own light. at NULL draws the
 * textures as they are.
 */
void gear_light(const float at[3], float strength, const float colour[3]);
void gear_draw(const C3D_Mtx *proj, const C3D_Mtx *view, u32 *draws, u32 *tris);
