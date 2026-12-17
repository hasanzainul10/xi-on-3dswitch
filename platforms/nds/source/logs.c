/* SPDX-License-Identifier: MIT */
/*
 * The log pages of platforms/3ds/zone_main.c. A plain DS is short of
 * memory, so a list holds the names of the files its rows are from until
 * it is left, and the text of one row is read from the card.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/names.h"
#include "data.h"
#include "logs.h"
#include "guide.h"
#include "page.h"
#include "records.h"
#include "sound.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define GOLD 0xFFD870FFu

#define QUEST_AREAS 11
#define MISSION_FILE 16 /* the nations' missions' file, then the others' */
#define KEY_FILE 255 /* a key item's row */
#define LOG_ROWS 640
/* the most files one list's rows are from: the three add-ons' */
#define HELD 3
/* a text page's first row, and how many it has */
#define TEXT_Y (TAB_Y + 2)
#define TEXT_ROWS (TAB_ROWS - 3)
#define HEAD_ROWS 2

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

static enum { SHUT, CHOOSE, ROWS, TEXT } view;
static enum log_kind kind;
static struct xi_zone *zone;
/* each CHOOSE page's cursor, kept for when it opens again */
static int choose_at[2], choose_top[2];
static int at, top;
static struct log_row {
	u8 file, state;
	u16 id;
} row_list[LOG_ROWS];
static int nrows;
static const char *title;
static struct {
	int file;
	struct names names;
} held[HELD];
static int nheld;
static struct far_names texts;
/* the row's text, and how far down it is read */
static const char *body;
/* Chronicle's guide of the row, when it is what body shows */
static char *guide;
static int skip, lines, fit;

static void open_text_file(int file)
{
	char path[64];

	if (texts.f)
		fclose(texts.f);
	/* one file's cached texts must not answer for another's */
	memset(&texts, 0, sizeof(texts));
	snprintf(path, sizeof(path), "%s/logs/%dd.bin", data_dir(), file);
	open_far_names(&texts, path);
}

static void free_rows(void)
{
	while (nheld)
		free(held[--nheld].names.bin);
	if (texts.f)
		fclose(texts.f);
	memset(&texts, 0, sizeof(texts));
	nrows = 0;
}

static const struct names *names_of(int file)
{
	char path[64];
	int i;

	if (file == KEY_FILE)
		return &g_key_item_names;
	for (i = 0; i < nheld; i++)
		if (held[i].file == file)
			return &held[i].names;
	if (nheld == HELD)
		return NULL;
	held[nheld].file = file;
	held[nheld].names = (struct names){ 0 };
	snprintf(path, sizeof(path), "%s/logs/%d.bin", data_dir(), file);
	load_names(&held[nheld].names, path);
	return &held[nheld++].names;
}

static const char *name_of(const struct log_row *r)
{
	const struct names *t = names_of(r->file);
	const char *s = t ? name_in(t, r->id) : "?";

	return *s == '+' ? s + 1 : s;
}

static int log_bit(int log, int k)
{
	return log >= 0 && log < XI_LOGS && k >= 0 && k < 256 &&
	       zone->log[log][k >> 3] >> (k & 7) & 1;
}

static u32 log_word(const u8 *p, int where)
{
	u32 v;

	memcpy(&v, p + where, 4);
	return v;
}

/* a quest area's logs: those under way and those done */
static void quest_logs(int area, int *now, int *done)
{
	*now = area < 8 ? XI_LOG_QUESTS + area : 28 + 2 * (area - 8);
	*done = area < 8 ? XI_LOG_DONE + area : *now + 1;
}

static void add(int file, u32 id, int state)
{
	struct log_row *r;

	if (nrows == LOG_ROWS || id > 0xFFFF)
		return;
	r = &row_list[nrows++];
	r->file = (u8)file;
	r->id = (u16)id;
	r->state = (u8)state;
}

static int quest_count(int area, int done)
{
	int now, fin, k, n = 0;

	quest_logs(area, &now, &fin);
	for (k = 0; k < 256; k++)
		n += log_bit(done ? fin : now, k);
	return n;
}

static void quest_rows(int area)
{
	int now, done, k;

	quest_logs(area, &now, &done);
	for (k = 0; k < 256; k++)
		if (log_bit(now, k))
			add(area, k, ROW_NOW);
	for (k = 0; k < 256; k++)
		if (log_bit(done, k))
			add(area, k, ROW_DONE);
}

/* those of log done from bit first, count of them, numbered from 0 */
static void mission_done(int file, int log, int first, int count)
{
	int k;

	for (k = 0; k < count; k++)
		if (log_bit(log, first + k))
			add(file, k, ROW_DONE);
}

/*
 * A story's missions: the one we are on, then those done. The one we are
 * on is in the 0xFFFF log, but for Aht Urhgan's, the Goddess's, Assault's
 * and the Campaign's, which are among Aht Urhgan's quests from byte 16.
 */
static void mission_rows(int story)
{
	const u8 *m = zone->missions, *t = zone->log[XI_LOG_QUESTS + 6];
	u32 nation = log_word(m, 0), addons = m[20] | m[21] << 8;

	switch (story) {
	case MIS_NATION:
		if (nation < 3) {
			add(MISSION_FILE + nation, log_word(m, 4), ROW_NOW);
			mission_done(MISSION_FILE + nation,
				     XI_LOG_MISSIONS_DONE, nation * 64, 64);
		}
		break;
	case MIS_ZILART:
		add(MISSION_FILE + 3, log_word(m, 8), ROW_NOW);
		mission_done(MISSION_FILE + 3, XI_LOG_MISSIONS_DONE, 192, 64);
		break;
	case MIS_PROMATHIA:
		add(MISSION_FILE + 4, log_word(m, 12), ROW_NOW);
		break;
	case MIS_AHT_URHGAN:
		add(MISSION_FILE + 5, log_word(t, 20), ROW_NOW);
		mission_done(MISSION_FILE + 5, XI_LOG_MISSIONS_DONE2, 0, 64);
		break;
	case MIS_ASSAULT:
		add(MISSION_FILE + 7, log_word(t, 16), ROW_NOW);
		mission_done(MISSION_FILE + 7, XI_LOG_DONE + 6, 128, 128);
		break;
	case MIS_GODDESS:
		add(MISSION_FILE + 6, log_word(t, 24), ROW_NOW);
		mission_done(MISSION_FILE + 6, XI_LOG_MISSIONS_DONE2, 64, 64);
		break;
	case MIS_CAMPAIGN:
		add(MISSION_FILE + 8, log_word(t, 28), ROW_NOW);
		break;
	case MIS_ADDONS:
		add(MISSION_FILE + 9, addons & 15, ROW_NOW);
		add(MISSION_FILE + 10, addons >> 4 & 15, ROW_NOW);
		add(MISSION_FILE + 11, addons >> 8 & 15, ROW_NOW);
		break;
	case MIS_ADOULIN:
		add(MISSION_FILE + 12, log_word(m, 24), ROW_NOW);
		break;
	default:
		add(MISSION_FILE + 13, log_word(m, 28), ROW_NOW);
		break;
	}
}

static void key_item_rows(void)
{
	int t, k;

	for (t = 0; t < XI_KEY_TABLES; t++)
		for (k = 0; k < 512; k++)
			if (zone->key_items[t][k >> 3] >> (k & 7) & 1)
				add(KEY_FILE, t * 512 + k, ROW_NOW);
}

/*
 * A story with no mission under way is sent a number no mission has, so
 * rows without a name are dropped
 */
static void drop_unnamed(void)
{
	int k, n = 0;

	for (k = 0; k < nrows; k++)
		if (strcmp(name_of(&row_list[k]), "?"))
			row_list[n++] = row_list[k];
	nrows = n;
}

static int choices(void)
{
	/* the quests' last choice is the Records of Eminence */
	return kind == LOG_QUESTS ? QUEST_AREAS + 1 : MISSION_KINDS;
}

static void show_rows(void)
{
	free_rows();
	at = top = 0;
	view = ROWS;
	if (kind == LOG_KEY_ITEMS) {
		title = "Key Items";
		key_item_rows();
	} else if (kind == LOG_QUESTS) {
		title = quest_area[choose_at[kind]];
		quest_rows(choose_at[kind]);
	} else {
		title = mission_kind[choose_at[kind]];
		mission_rows(choose_at[kind]);
		drop_unnamed();
	}
}

static int count_lines(const char *s)
{
	return page_wrap(0, 0, 0, s, WHITE);
}

static void show_text(void)
{
	const struct log_row *r = &row_list[at];
	int head;

	open_text_file(r->file);
	body = far_name(&texts, r->id);
	if (!strcmp(body, "?"))
		body = "";
	head = count_lines(name_of(r));
	fit = TEXT_ROWS - (head > HEAD_ROWS ? HEAD_ROWS : head);
	lines = count_lines(body);
	skip = 0;
	view = TEXT;
}

void logs_open(struct xi_zone *z, enum log_kind k)
{
	zone = z;
	kind = k;
	if (kind == LOG_KEY_ITEMS)
		show_rows();
	else
		view = CHOOSE;
}

bool logs_shown(void)
{
	return view != SHUT;
}

static void drop_guide(void);

void logs_close(void)
{
	drop_guide();
	free_rows();
	view = SHUT;
}

static void show_guide(void)
{
	const struct log_row *r = &row_list[at];
	int head = count_lines(name_of(r));

	guide = guide_text(kind == LOG_QUESTS, name_of(r));
	if (!guide) {
		chat_line(0, "No guide for this one on the card.");
		return;
	}
	body = guide;
	fit = TEXT_ROWS - (head > HEAD_ROWS ? HEAD_ROWS : head);
	lines = count_lines(body);
	skip = 0;
	view = TEXT;
}

static void drop_guide(void)
{
	free(guide);
	guide = NULL;
	guide_close();
}

static void back(void)
{
	drop_guide();
	if (view == TEXT)
		view = ROWS;
	else if (view == ROWS && kind != LOG_KEY_ITEMS) {
		free_rows();
		view = CHOOSE;
	} else {
		logs_close();
	}
}

/* a touch picks a row, and a second on it opens it */
static bool touched(int touch_y, int n, int *c, int first)
{
	int k = page_row_at(touch_y, n, first);

	if (k < 0)
		return false;
	if (k == *c)
		return true;
	sound_play(SOUND_MOVE);
	*c = k;
	return false;
}

/* a text page's scrolling: the D-pad a line, L, R and a touch a page */
static void scroll(uint32_t down)
{
	int was = skip, most = lines > fit ? lines - fit : 0;

	if (down & KEY_UP)
		skip--;
	if (down & KEY_DOWN)
		skip++;
	if (down & (KEY_LEFT | KEY_L))
		skip -= fit;
	if (down & (KEY_RIGHT | KEY_R))
		skip += fit;
	if (down & KEY_TOUCH)
		skip = skip == most ? 0 : skip + fit;
	skip = skip < 0 ? 0 : skip > most ? most : skip;
	if (skip != was)
		sound_play(SOUND_MOVE);
}

void logs_input(struct xi_zone *z, uint32_t down, int touch_y)
{
	int *c, *first, n, was;
	bool chosen;

	zone = z;
	if (!zone || view == SHUT) {
		logs_close();
		return;
	}
	if (down & KEY_B) {
		sound_play(SOUND_CANCEL);
		back();
		return;
	}
	if (view == TEXT) {
		scroll(down);
		return;
	}
	c = view == CHOOSE ? &choose_at[kind] : &at;
	first = view == CHOOSE ? &choose_top[kind] : &top;
	n = view == CHOOSE ? choices() : nrows;
	if (view == ROWS && kind != LOG_KEY_ITEMS && nrows && at < nrows &&
	    down & KEY_Y) {
		sound_play(SOUND_CONFIRM);
		show_guide();
		return;
	}
	chosen = down & KEY_A;
	if (down & KEY_TOUCH)
		chosen = touched(touch_y, n, c, *first);
	was = *c;
	list_move(down, n, PAGE_ROWS, c, first);
	if (*c != was)
		sound_play(SOUND_MOVE);
	/* a key item has nothing to read */
	if (!chosen || *c >= n || (view == ROWS && kind == LOG_KEY_ITEMS))
		return;
	sound_play(SOUND_CONFIRM);
	if (view == CHOOSE && kind == LOG_QUESTS && *c == QUEST_AREAS) {
		logs_close();
		records_open(zone, RECORDS_ROE);
	} else if (view == CHOOSE)
		show_rows();
	else
		show_text();
}

static void choose_row(int k, struct row *r)
{
	if (kind == LOG_MISSIONS) {
		snprintf(r->left, sizeof(r->left), "%s", mission_kind[k]);
		return;
	}
	if (k == QUEST_AREAS) {
		snprintf(r->left, sizeof(r->left), "Records of Eminence");
		return;
	}
	snprintf(r->left, sizeof(r->left), "%s", quest_area[k]);
	snprintf(r->right, sizeof(r->right), "%d / %d", quest_count(k, 0),
		 quest_count(k, 1));
}

static void log_row(int k, struct row *r)
{
	const struct log_row *w = &row_list[k];

	snprintf(r->left, sizeof(r->left), "%s", name_of(w));
	if (w->file != KEY_FILE)
		snprintf(r->right, sizeof(r->right), "%s",
			 w->state == ROW_DONE ? "Done" : "Current");
	r->colour = w->state == ROW_DONE ? GREY : WHITE;
}

static void draw_text(void)
{
	const struct log_row *w = &row_list[at];

	page_window(title, w->state == ROW_DONE ? "Done" : "");
	page_wrap(TEXT_Y, HEAD_ROWS, 0, name_of(w), GOLD);
	page_wrap(TEXT_Y + TEXT_ROWS - fit, fit, skip, body, WHITE);
	page_keys(lines > fit ? "Up/Down scroll  B back" : "B back");
}

void logs_draw(struct xi_zone *z)
{
	zone = z;
	if (!zone)
		return;
	if (view == CHOOSE)
		page_list(kind == LOG_QUESTS ? "Quests" : "Missions", NULL,
			  choices(), choose_at[kind], choose_top[kind],
			  choose_row, NULL, "A open  B back  X close");
	else if (view == ROWS)
		page_list(title, NULL, nrows, at, top, log_row,
			  zone->logs ? "None" : "Not sent yet",
			  kind == LOG_KEY_ITEMS ?
				  "B back  X close" :
				  "A read  Y guide  B back  X close");
	else if (view == TEXT)
		draw_text();
}
