/*
 * The game's event scripts, run as the PC client runs them (event.c):
 * what an NPC says, the choices it offers and what goes back to the
 * server. A zone's scripts and its lines are the zone's event and
 * dialogue files, which tools/events3ds.py copies to the card.
 *
 * The viewer starts an event when the server begins one, calls
 * ev_run() each frame, shows ev_text() or ev_choice() while the script
 * waits on the player, and sends what ev_reply() gives.
 */
#pragma once
#include <stdint.h>

enum ev_state {
	EV_OFF, /* no event, or it ended */
	EV_RUN, /* running, or waiting on the server */
	EV_TEXT, /* a line shows until the player goes on */
	EV_ASK, /* choices show until the player picks one */
	EV_NUMBER, /* a number is asked for, as how many to buy */
	EV_STRING, /* text is asked for: a password, a partner's name */
};

/* The zone's files: 1 when its scripts are there. */
int ev_zone(int zone);

/*
 * Who we are, for the scripts that ask: our id, name, main job and
 * level, and race (1 to 8)
 */
void ev_player(uint32_t id, const char *name, int job, int level, int race);

/*
 * Starts event id of the NPC's (its id and index; ours for the zone's
 * own events) with the server's eight numbers. 1 when its script was
 * found, 0 when the viewer must end it itself.
 */
int ev_start(uint32_t npc, uint16_t index, uint16_t id, const int32_t num[8]);

/*
 * Runs the scripts until they wait, dt seconds since the last time. Its
 * state.
 */
int ev_run(float dt);
int ev_state(void);

/*
 * The next cutscene the script starts (0x45): its file's number (the
 * viewer's zones/cut<n>.bin, tools/cutscenes3ds.py) and its schedule's
 * four letters. 1 with them, 0 when there are no more.
 */
int ev_cutscene(int *file, char name[4]);

/* 1 while the script holds the camera (0x46), from the player */
int ev_camera_held(void);
/*
 * The next action the script plays on an actor (0x66, 0x2C): who, the
 * value of its files and its scheduler's name; 1 with one, 0 when there
 * are no more
 */
int ev_action(uint32_t *who, uint32_t *value, char name[4]);
/*
 * Set in an action's value when 0x5B played it (its files by the
 * value's range, for the NPC's own skeleton), not 0x66
 */
#define EV_MODEL_ACTION 0x80000000u
/*
 * Set too when a schedule's load played it (0x45, 0x62 and the like):
 * the rest of the value is its cutscene file's number. Most such
 * schedules move no one.
 */
#define EV_SCENE_ACTION 0x40000000u
/*
 * The next actor the script hides for the event (0x22, 0x4E, or a fade
 * to nothing, 0x6C) or shows again: 1 with one, 0 when there are no
 * more
 */
int ev_hide(uint32_t *who, int *hidden);
/* the next NPC the event uses, each once; 0 when there is no new one */
int ev_cast(uint32_t *who);
/* The viewer's: 1 while who plays an action (for 0x53) */
int ev_actor_busy(uint32_t who);
/*
 * The viewer's, for 0xC2: a bit for each party or alliance member (by
 * their place in its list, 0 to 19), not us, whose Mog House is open to
 * us (0x0DD's +0x1B); and the id of the member at a place, 0 for one
 * whose house is not open
 */
uint32_t ev_mog_hosts(void);
uint32_t ev_mog_host(int place);
/* The viewer's: the name of the party member at a place (code 0x19) */
const char *ev_member_name(int place);

/* The cutscene ev_cutscene() gave so has played, or could not be */
void ev_cut_done(const char name[4]);

/*
 * The next entity the script turns, towards another (0x1E, 0x4A, 0x79)
 * or to a heading (0x39, 0x4B): 1 with who and at whom, or with at 0 and
 * yaw; 0 when there are no more
 */
int ev_look(uint32_t *who, uint32_t *at, float *yaw);

/*
 * A place the script puts an actor for its scene (0x36, 0x37, 0xBA), or
 * walks it to (0x1F, 0x31, 0x5A). The place is x, height, z as entities'
 * are, and yaw counts only when turns is set.
 */
struct ev_mark {
	uint32_t who;
	float pos[3], yaw;
	int turns, walks;
};

/*
 * The hour (0x77) and weather the script sets for its scene, and the
 * music's volume (0x5D, of 127); each -1 when it sets none
 */
int ev_hour(void);
int ev_weather(void);
int ev_volume(void);
/* 1 while the script has the HUD hidden (0x67) */
int ev_hud_hidden(void);
/* The next song for a zone music slot (0x5C): 1 with it, 0 for no more */
int ev_music(int *slot, int *song);
/* The next door opened (status 8) or shut (9): 1 with it, 0 for no more */
int ev_door(uint32_t *who, int *status);
/* The next actor whose motion ends (0x5E, 0x6B): 1 with it, 0 for no more */
int ev_stop(uint32_t *who);

/*
 * A change to an actor's look: a slot of it (0 to 8), its race, its
 * size in hundredths, or its name
 */
#define EV_WEAR_RACE 9
#define EV_WEAR_SIZE 10
#define EV_WEAR_NAME 11
struct ev_wear {
	uint32_t who;
	int slot, value;
	char name[17];
};
int ev_wear(struct ev_wear *l);

/* a spell an actor casts on another */
struct ev_magic {
	uint32_t caster, target;
	int spell;
};
int ev_magic(struct ev_magic *c);

/* a named place to mark on a zone's map */
struct ev_marker {
	int zone, index;
	float x, z;
	char name[17];
};
int ev_marker(struct ev_marker *m);

/*
 * The zone whose map the event's scene is in (0x34, 0x35), 0 when the
 * script gives none
 */
int ev_area(void);
/* 1 while the event has actor who's mouth not move (0x94) */
int ev_mouth_off(uint32_t who);

/* the zone's map the event opens */
int ev_map(int *zone, int *number);
/* The viewer's: who's speed, units a second, 0 when unknown */
float ev_actor_speed(uint32_t who);

/* The next place given: 1 with it, 0 when there are no more */
int ev_mark(struct ev_mark *m);

/* Where an actor stands and faces: 1 with it, 0 when unknown. The viewer's */
int ev_actor_at(uint32_t who, float pos[3], float *yaw);

/*
 * The next motion the script plays on an actor (0x63 on its own actor,
 * 0x6E on any): the actor's id and an emote's number (LandSandBoat's
 * xi.emote) and parameter. 1 with them, 0 when there are no more.
 */
int ev_emote(uint32_t *who, int *emote, int *param);

/* The item whose details the script shows (0x93), or 0 */
int ev_item(void);

/* 1 while the script waits for the server's answer to an update */
int ev_waiting(void);

/* The server's new numbers, and its answer to an update of ours. */
void ev_numbers(const int32_t num[8]);
/*
 * The event's four strings (0x033 begins an event with them, 0x05D
 * changes them): a line's code 0x1C k names string k. Empty ones name
 * us instead, as events without strings do.
 */
void ev_strings(const char strings[4][16]);
void ev_answered(void);

/* The line that shows: its text, lines split by '\n', and who says it */
const char *ev_text(void);
uint32_t ev_speaker(void);

/*
 * The choices that show: the question, and the choices (*n of them) as
 * lines from *list, split by '\n'; *at is the one first lit
 */
const char *ev_choice(const char **list, int *n, int *at);

/* Ends the event at once, as cancelling it does (0x40000000 to the server) */
void ev_abort(void);

/* The player goes on from a line, or picks choice k (-1 for none) */
void ev_next(void);
void ev_pick(int k);

/*
 * While EV_NUMBER: the most digits the number may have, and the number
 * the player gives (-1 when they give none)
 */
int ev_number_digits(void);
void ev_give_number(long number);
/*
 * While EV_STRING: the text the player gives (NULL or "" when they give
 * none). The script then sends it (ev_string_reply) and waits for the
 * server's answer.
 */
void ev_give_string(const char *text);
/* The text to send the server now (0x060), if any: 1 with it */
int ev_string_reply(char text[16]);

/*
 * What to send the server now (0x05B), if anything: the option, and 1
 * for an update or 0 for the end. 1 when there is something. An update
 * with a place (0x05C) is 2, its place from ev_reply_place().
 */
int ev_reply(uint32_t *option, int *update);
/* The last reply's place: x, height, z, and the turn (256 a circle) */
void ev_reply_place(float pos[3], uint8_t *dir);

/*
 * A line of the zone's dialogue file as text, with its numbers num[0
 * to 3] (an NPC's 0x02A): for the lines NPCs say outside an event
 */
void ev_line(int message, const int32_t num[4], char *out, int size);
/* As ev_line, the name its name codes give being name (0x027's) */
void ev_line_named(int message, const int32_t num[4], const char *name,
		   char *out, int size);

/* Names an entity by id, for a line's speaker: the viewer's */
const char *ev_name_of(uint32_t id);

/* the tables a line names things from */
enum {
	EV_ITEMS = 0x24,
	EV_COUNTED = 0x29, /* how many of an item: "5 fire crystals" */
	EV_KEY_ITEMS = 0x33,
	EV_ZONES = 0x38,
};

/* Names thing number of a table (EV_ITEMS...), or "": the viewer's */
const char *ev_name_in(int table, long number);
/*
 * An item's name as the log counts it: "fire crystal" for one, "fire
 * crystals" for more (EV_COUNTED). The viewer's.
 */
const char *ev_item_counted(long item, long count);
