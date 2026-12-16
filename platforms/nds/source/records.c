/* SPDX-License-Identifier: MIT */
/*
 * Records of Eminence and Unity (records.h). The records' file is too big
 * for a plain DS, so a page holds its categories and each record's gates,
 * which the counts need, and reads a record and its text from the card.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <nds.h>

#include "../../3ds/hotbar.h"
#include "../../3ds/net/xinet.h"
#include "data.h"
#include "page.h"
#include "records.h"
#include "settings.h"
#include "sound.h"

#define WHITE 0xFFFFFFFFu
#define GREY 0x9090A0FFu
#define DIM 0x707888FFu
#define GOLD 0xFFD870FFu
#define NOW 0x80E0FFFFu

#define RECORDS 4096
#define RECORD 40
#define NODE 16
#define SLOTS 64
#define CURRENT 32 /* the game's list: 63, 42, then 0 to 29 */
#define NAME 48
#define BODY 1024
/* the names kept, a screen of them and the headings */
#define CACHE 12
/* a guide's first row, and how many it has with its title */
#define GUIDE_Y (TAB_Y + 2)
#define GUIDE_ROWS (TAB_ROWS - 3)
/* a title has one row or this many */
#define TITLE_ROWS 2

enum { ROE_NOT, ROE_SET, ROE_DONE, ROE_AGAIN, ROE_LOCKED };
static const char *const said[] = { "", "Set", "Done", "Set again", "Locked" };

struct roe {
	FILE *f;
	u16 ncats, nsubs;
	u32 nlisted, ngates, records_at;
	/* each record's first gate and how many, 0 for no record */
	u16 gate_at[RECORDS];
	u8 ngate[RECORDS];
	struct {
		u32 at;
		char text[NAME];
	} name[CACHE];
	int next;
	u16 current[CURRENT];
	int ncurrent;
	/* the guide's record, or -1, and its text */
	int id;
	u32 shown;
	char title[NAME], body[BODY];
	/* the text's rows scrolled past and in all, and the title's */
	int skip, lines, title_rows;
	/* the categories, sub-categories, listed ids and gates */
	u8 head[];
};

enum { UNITY_MENU, UNITY_INFO, UNITY_RANKINGS, UNITY_LAST, UNITY_THIS };
enum { ROW_INFO, ROW_RANKINGS, ROW_LISTS, MENU_ROWS };
#define INFO_ROWS 7
#define CHAT_ROW 5
#define LEADERS 11
#define MOST_POINTS 999999
#define MOST_ACCOLADES 99999
static const char *const leader[LEADERS + 1] = {
	"None",		 "Pieuje",   "Ayame",	   "Invincible Shield",
	"Apururu",	 "Maat",     "Aldo",	   "Jakoh Wahcondalo",
	"Naja Salaheem", "Flaviria", "Yoran-Oran", "Sylvie",
};

static enum { SHUT, HOME, SUBS, OBJS, GUIDE, UNITY } view;
static struct xi_zone *zone;
static struct roe *roe;
static int cat, sub, unity_view;
/* the cursor and first row of each list: HOME, SUBS, OBJS and Unity's */
static int at[4], top[4];

static u32 word(const u8 *p, int where)
{
	u32 v;

	memcpy(&v, p + where, 4);
	return v;
}

static u16 half(const u8 *p, int where)
{
	u16 v;

	memcpy(&v, p + where, 2);
	return v;
}

static const u8 *cat_at(int k)
{
	return roe->head + NODE * k;
}

static const u8 *sub_at(int k)
{
	return cat_at(roe->ncats) + NODE * k;
}

static u16 listed(u32 k)
{
	return half(sub_at(roe->nsubs), 2 * k);
}

static u32 gate(u32 k)
{
	return word(sub_at(roe->nsubs), 2 * roe->nlisted + 4 * k);
}

/* the file's head checked, and where its records start */
static bool read_head(FILE *f, u8 *h, u32 *head_bytes)
{
	if (fread(h, 1, 20, f) != 20 || memcmp(h, "XC3R0001", 8))
		return false;
	*head_bytes = NODE * (half(h, 8) + half(h, 10)) + 2 * word(h, 12) +
		      4 * word(h, 16);
	return true;
}

static FILE *open_file(void)
{
	char path[64];

	snprintf(path, sizeof(path), "%s/chronicle_roe.bin", data_dir());
	return fopen(path, "rb");
}

/* every record's gates, read a few records at a time */
static bool read_gates(struct roe *r)
{
	u8 some[32 * RECORD];
	int i, k;

	if (fseek(r->f, r->records_at, SEEK_SET))
		return false;
	for (i = 0; i < RECORDS; i += 32) {
		if (fread(some, RECORD, 32, r->f) != 32)
			return false;
		for (k = 0; k < 32; k++) {
			const u8 *p = some + RECORD * k;

			r->gate_at[i + k] = (u16)word(p, 28);
			r->ngate[i + k] = p[32];
		}
	}
	return true;
}

static void unload(void)
{
	if (!roe)
		return;
	fclose(roe->f);
	free(roe);
	roe = NULL;
}

static bool load(void)
{
	u8 h[20];
	u32 bytes;
	FILE *f;

	if (roe)
		return true;
	f = open_file();
	if (!f || !read_head(f, h, &bytes)) {
		if (f)
			fclose(f);
		return false;
	}
	roe = calloc(1, sizeof(*roe) + bytes);
	if (!roe) {
		fclose(f);
		return false;
	}
	roe->f = f;
	roe->ncats = half(h, 8);
	roe->nsubs = half(h, 10);
	roe->nlisted = word(h, 12);
	roe->ngates = word(h, 16);
	roe->records_at = 20 + bytes;
	roe->id = -1;
	if (fread(roe->head, 1, bytes, f) != bytes || !read_gates(roe)) {
		unload();
		return false;
	}
	return true;
}

/* the string at offset at of those after the records, into out */
static void read_text(FILE *f, u32 strings, u32 where, char *out, int size)
{
	size_t n = 0;

	if (!fseek(f, strings + where, SEEK_SET))
		n = fread(out, 1, size - 1, f);
	out[n] = 0;
}

/* a name of the file's, kept for the next few times it is drawn */
static const char *text(u32 where)
{
	int k;

	for (k = 0; k < CACHE; k++)
		if (roe->name[k].at == where && roe->name[k].text[0])
			return roe->name[k].text;
	k = roe->next;
	roe->next = (k + 1) % CACHE;
	roe->name[k].at = where;
	read_text(roe->f, roe->records_at + RECORDS * RECORD, where,
		  roe->name[k].text, NAME);
	return roe->name[k].text;
}

static void record(int id, u8 *out)
{
	if (fseek(roe->f, roe->records_at + RECORD * id, SEEK_SET) ||
	    fread(out, 1, RECORD, roe->f) != RECORD)
		memset(out, 0, RECORD);
}

const char *records_name(uint32_t id)
{
	static char name[NAME];
	u8 h[20], r[4];
	u32 bytes;
	FILE *f = open_file();

	snprintf(name, sizeof(name), "an objective");
	if (!f)
		return name;
	if (id < RECORDS && read_head(f, h, &bytes) &&
	    !fseek(f, 20 + bytes + RECORD * id, SEEK_SET) &&
	    fread(r, 1, 4, f) == 4 && word(r, 0))
		read_text(f, 20 + bytes + RECORDS * RECORD, word(r, 0), name,
			  sizeof(name));
	fclose(f);
	return name;
}

static bool is_done(int id)
{
	return id >= 0 && id < RECORDS &&
	       zone->roe_done[id >> 3] >> (id & 7) & 1;
}

/* its slot among those set, or -1 */
static int slot_of(int id)
{
	int i;

	for (i = 0; i < SLOTS; i++)
		if ((int)(zone->roe_slot[i] & 0xFFF) == id && id)
			return i;
	return -1;
}

/* whether gates n from at all pass, as the client ANDs them */
static bool gates_pass(u32 from, int n)
{
	int i;

	for (i = 0; i < n && from + i < roe->ngates; i++) {
		u32 g = gate(from + i), kind = g >> 16, v = g & 0xFFFF;

		if ((kind == 1 && zone->roe_quarters == 15 && !is_done((int)v)))
			return false;
		if (kind == 6 && zone->roe_gate[(v >> 8) & 7] != (v & 0xFF))
			return false;
		if (kind == 7 && zone->unity && zone->unity != v)
			return false;
	}
	return true;
}

/* a record's state, in sub-category s of category c when known */
static int status(int id, const u8 *s, const u8 *c)
{
	bool set = slot_of(id) >= 0;

	if (is_done(id))
		return set ? ROE_AGAIN : ROE_DONE;
	if (set)
		return ROE_SET;
	if (!gates_pass(roe->gate_at[id], roe->ngate[id]) ||
	    (s && !gates_pass(word(s, 8), s[12])) ||
	    (c && !gates_pass(word(c, 8), c[12])))
		return ROE_LOCKED;
	return ROE_NOT;
}

/* a sub-category's objectives done, of those not locked */
static void count_sub(const u8 *s, const u8 *c, int *done, int *total)
{
	u32 first = half(s, 4), k;

	for (k = first; k < first + half(s, 6) && k < roe->nlisted; k++) {
		int id = listed(k) % RECORDS, st = status(id, s, c);

		*total += st != ROE_LOCKED;
		*done += st == ROE_DONE || st == ROE_AGAIN;
	}
}

static void count_cat(int k, int *done, int *total)
{
	const u8 *c = cat_at(k);
	int first = half(c, 4), i;

	for (i = first; i < first + half(c, 6) && i < roe->nsubs; i++)
		count_sub(sub_at(i), c, done, total);
}

/* the objectives set, in the game's order */
static void find_current(void)
{
	static const int head[] = { 63, 42 };
	int i;

	roe->ncurrent = 0;
	for (i = -2; i < 30; i++) {
		u32 v = zone->roe_slot[i < 0 ? head[i + 2] : i] & 0xFFF;

		if (v)
			roe->current[roe->ncurrent++] = (u16)v;
	}
}

static void name_row(int id, struct row *r)
{
	u8 rec[RECORD];
	int slot = slot_of(id), st = status(id, NULL, NULL);

	record(id, rec);
	snprintf(r->left, sizeof(r->left), "%s", text(word(rec, 0)));
	if (slot >= 0)
		snprintf(r->right, sizeof(r->right), "%lu/%lu",
			 (unsigned long)(zone->roe_slot[slot] >> 12),
			 (unsigned long)word(rec, 8));
	else
		snprintf(r->right, sizeof(r->right), "%s", said[st]);
	r->colour = slot >= 0	     ? NOW :
		    st == ROE_DONE   ? GREY :
		    st == ROE_LOCKED ? DIM :
				       WHITE;
}

static int list_rows(void)
{
	if (view == HOME)
		return roe->ncats + 1 + roe->ncurrent;
	return half(view == SUBS ? cat_at(cat) : sub_at(sub), 6);
}

/* the record of the list's row k, or -1 for a heading */
static int row_record(int k)
{
	if (view == OBJS) {
		u32 i = half(sub_at(sub), 4) + k;

		return i < roe->nlisted ? listed(i) % RECORDS : -1;
	}
	if (view == HOME && k > roe->ncats)
		return roe->current[k - roe->ncats - 1];
	return -1;
}

static void roe_row(int k, struct row *r)
{
	int done = 0, total = 0;

	if (row_record(k) >= 0) {
		name_row(row_record(k), r);
		return;
	}
	if (view == HOME && k == roe->ncats) {
		snprintf(r->left, sizeof(r->left), "Current");
		snprintf(r->right, sizeof(r->right), "%d/30", roe->ncurrent);
		r->colour = GREY;
		return;
	}
	if (view == HOME) {
		count_cat(k, &done, &total);
		snprintf(r->left, sizeof(r->left), "%s",
			 text(word(cat_at(k), 0)));
	} else if (view == SUBS) {
		const u8 *s = sub_at(half(cat_at(cat), 4) + k);

		count_sub(s, cat_at(cat), &done, &total);
		snprintf(r->left, sizeof(r->left), "%s", text(word(s, 0)));
	}
	snprintf(r->right, sizeof(r->right), "%d/%d", done, total);
}

/* a set record whose count has reached its goal: its reward to claim */
static bool claimable(int id, u32 goal)
{
	int slot = slot_of(id);

	return slot >= 0 && goal && (zone->roe_slot[slot] >> 12) >= goal;
}

/* the guide's record written out as its text */
static void write_guide(void)
{
	u8 r[RECORD];
	char about[512], state[48];
	int slot = slot_of(roe->id), st = status(roe->id, NULL, NULL);

	record(roe->id, r);
	roe->shown = zone->roe_changes;
	snprintf(roe->title, sizeof(roe->title), "%s", text(word(r, 0)));
	read_text(roe->f, roe->records_at + RECORDS * RECORD, word(r, 4), about,
		  sizeof(about));
	if (slot >= 0)
		snprintf(state, sizeof(state), "%s  %lu/%lu", said[st],
			 (unsigned long)(zone->roe_slot[slot] >> 12),
			 (unsigned long)word(r, 8));
	else
		snprintf(state, sizeof(state), "%s%sGoal %lu%s", said[st],
			 *said[st] ? "  " : "", (unsigned long)word(r, 8),
			 r[33] ? "  (repeatable)" : "");
	snprintf(roe->body, sizeof(roe->body),
		 "%s\nRewards: %lu sparks, %lu EXP, %lu CP, %lu accolades\n%s",
		 state, (unsigned long)word(r, 12), (unsigned long)word(r, 16),
		 (unsigned long)word(r, 20), (unsigned long)word(r, 24), about);
	roe->lines = page_wrap(0, 0, 0, roe->body, WHITE);
	roe->title_rows =
		page_wrap(0, 0, 0, roe->title, GOLD) > 1 ? TITLE_ROWS : 1;
}

/* what A and Y do on the guide's record */
static const char *guide_keys(void)
{
	u8 r[RECORD];
	int st = status(roe->id, NULL, NULL);

	record(roe->id, r);
	if (st == ROE_LOCKED)
		return "Not offered yet  B back";
	if (claimable(roe->id, word(r, 8)))
		return "A claim  Y take off  B back";
	if (slot_of(roe->id) >= 0)
		return "Y take off  B back";
	if (st == ROE_DONE && !r[33])
		return "Done for good  B back";
	return "A set as objective  B back";
}

/*
 * A week's ranking as the client works it out (FFXiMain 0x100fda80): a
 * Unity's points are its points over its members (0 with none), the
 * Unities sorted most first, ties by number; a rank is shared by equal
 * points and the next skips past them (1, 2, 2, 4). With all at 0 none
 * has a rank.
 */
static void ranking(int week, u32 points[XI_UNITIES], u8 order[XI_UNITIES],
		    u8 rank[XI_UNITIES])
{
	int i, j, any = 0;

	for (i = 0; i < XI_UNITIES; i++) {
		u32 members = zone->unity_members[week][i];

		points[i] = members ? zone->unity_points[week][i] / members : 0;
		order[i] = (u8)i;
		rank[i] = 0;
		any |= points[i] != 0;
	}
	if (!any)
		return;
	for (i = 1; i < XI_UNITIES; i++)
		for (j = i; j > 0 && points[order[j]] > points[order[j - 1]];
		     j--) {
			u8 t = order[j];

			order[j] = order[j - 1];
			order[j - 1] = t;
		}
	rank[order[0]] = 1;
	for (i = 1; i < XI_UNITIES; i++)
		rank[order[i]] = points[order[i]] == points[order[i - 1]] ?
					 rank[order[i - 1]] :
					 (u8)(i + 1);
}

static unsigned long capped(u32 points)
{
	return points < MOST_POINTS ? points : MOST_POINTS;
}

static void info_row(int k, struct row *r)
{
	static const char *const label[INFO_ROWS] = {
		"Current Unity", "Ranking Results",    "Partial Results",
		"Evaluation",	 "Partial Evaluation", "Unity chat",
		"Accolades",
	};
	u32 points[XI_UNITIES];
	u8 order[XI_UNITIES], rank[XI_UNITIES];
	int u = zone->unity < XI_UNITIES ? zone->unity : 0;

	snprintf(r->left, sizeof(r->left), "%s", label[k]);
	if (k == 0) {
		snprintf(r->right, sizeof(r->right), "%s",
			 leader[u <= LEADERS ? u : 0]);
	} else if (k == 1 || k == 2) {
		ranking(k == 2, points, order, rank);
		if (!u || !rank[u])
			snprintf(r->right, sizeof(r->right), "--");
		else
			snprintf(r->right, sizeof(r->right), "%u  %lupt",
				 rank[u], capped(points[u]));
	} else if (k == 3 || k == 4) {
		snprintf(r->right, sizeof(r->right), "%upt",
			 zone->unity_personal[k == 4]);
	} else if (k == CHAT_ROW) {
		snprintf(r->right, sizeof(r->right), "%s",
			 zone->unity_chat ? "Active" : "Inactive");
	} else {
		snprintf(r->right, sizeof(r->right), "%lu/%u",
			 (unsigned long)zone->unity_accolades, MOST_ACCOLADES);
	}
}

/* the leaders by rank, leader 0 left out */
static void rank_row(int k, struct row *r)
{
	u32 points[XI_UNITIES];
	u8 order[XI_UNITIES], rank[XI_UNITIES];
	int i, n = 0, u = 0;

	ranking(unity_view == UNITY_THIS, points, order, rank);
	for (i = 0; i < XI_UNITIES; i++)
		if (order[i] && n++ == k)
			u = order[i];
	if (u > LEADERS)
		u = 0;
	if (rank[u])
		snprintf(r->left, sizeof(r->left), "%u  %s", rank[u],
			 leader[u]);
	else
		snprintf(r->left, sizeof(r->left), "--  %s", leader[u]);
	snprintf(r->right, sizeof(r->right), "%lupt", capped(points[u]));
	if (u == zone->unity)
		r->colour = GOLD;
}

static void unity_row(int k, struct row *r)
{
	static const char *const menu[MENU_ROWS] = { "Unity Info",
						     "Ranking Info",
						     "Unity Lists" };

	switch (unity_view) {
	case UNITY_MENU:
		snprintf(r->left, sizeof(r->left), "%s", menu[k]);
		if (k == ROW_LISTS && !zone->unity)
			r->colour = GREY;
		break;
	case UNITY_INFO:
		info_row(k, r);
		break;
	case UNITY_RANKINGS:
		snprintf(r->left, sizeof(r->left), "%s",
			 k ? "Partial Results" : "Ranking Results");
		break;
	default:
		rank_row(k, r);
		break;
	}
}

static int unity_rows(void)
{
	static const int rows[] = { MENU_ROWS, INFO_ROWS, 2, LEADERS, LEADERS };

	return rows[unity_view];
}

void records_open(struct xi_zone *z, enum records_page page)
{
	zone = z;
	memset(at, 0, sizeof(at));
	memset(top, 0, sizeof(top));
	if (page == RECORDS_UNITY) {
		view = UNITY;
		unity_view = UNITY_MENU;
		xi_zone_unity_ask(z, 0);
		return;
	}
	view = HOME;
	load();
}

bool records_shown(void)
{
	return view != SHUT;
}

void records_close(void)
{
	unload();
	view = SHUT;
}

/* which of at[] and top[] the view's list uses */
static int list_of(void)
{
	return view == HOME ? 0 : view == SUBS ? 1 : view == OBJS ? 2 : 3;
}

static void unity_go(int to, int row)
{
	unity_view = to;
	at[3] = row;
	top[3] = 0;
}

static void back(void)
{
	switch (view) {
	case SUBS:
		view = HOME;
		break;
	case OBJS:
		view = SUBS;
		break;
	case GUIDE:
		/* the guide was opened from a sub-category, or from Current */
		view = at[0] > roe->ncats ? HOME : OBJS;
		if (view == HOME)
			find_current();
		break;
	case UNITY:
		if (unity_view >= UNITY_LAST)
			unity_go(UNITY_RANKINGS, unity_view == UNITY_THIS);
		else if (unity_view != UNITY_MENU)
			unity_go(UNITY_MENU, unity_view == UNITY_INFO ?
						     ROW_INFO :
						     ROW_RANKINGS);
		else
			records_close();
		break;
	default:
		records_close();
		break;
	}
}

/* A on the Unity page; our leader when Unity Lists is chosen */
static int unity_choose(int k)
{
	if (unity_view == UNITY_MENU) {
		if (k == ROW_LISTS)
			return zone->unity;
		unity_go(k == ROW_INFO ? UNITY_INFO : UNITY_RANKINGS, 0);
	} else if (unity_view == UNITY_INFO) {
		if (k != CHAT_ROW || !zone->unity)
			return 0;
		zone->unity_chat_on = !zone->unity_chat;
		settings_set("unity_chat", zone->unity_chat_on ? "1" : "0");
		xi_zone_unity_chat(zone, zone->unity_chat_on);
	} else if (unity_view == UNITY_RANKINGS) {
		xi_zone_unity_ask(zone, k);
		unity_go(k ? UNITY_THIS : UNITY_LAST, 0);
	}
	return 0;
}

static void open_guide(int id)
{
	roe->id = id;
	roe->skip = 0;
	view = GUIDE;
	write_guide();
}

static void roe_choose(int k)
{
	if (view == HOME && k < roe->ncats) {
		cat = k;
		view = SUBS;
		at[1] = top[1] = 0;
	} else if (view == SUBS) {
		sub = half(cat_at(cat), 4) + k;
		view = OBJS;
		at[2] = top[2] = 0;
	} else if (row_record(k) >= 0) {
		open_guide(row_record(k));
	}
}

static void guide_input(uint32_t down)
{
	u8 r[RECORD];
	int rows = GUIDE_ROWS - roe->title_rows;
	int most = roe->lines > rows ? roe->lines - rows : 0;

	if (down & KEY_UP)
		roe->skip--;
	if (down & KEY_DOWN)
		roe->skip++;
	if (down & (KEY_LEFT | KEY_L))
		roe->skip -= rows;
	if (down & (KEY_RIGHT | KEY_R))
		roe->skip += rows;
	if (down & KEY_TOUCH)
		roe->skip = roe->skip == most ? 0 : roe->skip + rows;
	roe->skip = roe->skip < 0 ? 0 : roe->skip > most ? most : roe->skip;
	record(roe->id, r);
	if (down & KEY_A && status(roe->id, NULL, NULL) == ROE_NOT)
		xi_zone_roe(zone, (u16)roe->id, 1);
	else if (down & KEY_A && claimable(roe->id, word(r, 8)))
		xi_zone_roe_claim(zone, (u16)roe->id);
	else if (down & KEY_Y && slot_of(roe->id) >= 0)
		xi_zone_roe(zone, (u16)roe->id, 0);
	else
		return;
	sound_play(SOUND_CONFIRM);
}

int records_input(struct xi_zone *z, uint32_t down, int touch_y)
{
	int list, n, k, was;
	bool chosen;

	zone = z;
	if (!zone || view == SHUT) {
		records_close();
		return 0;
	}
	if (!down)
		return 0;
	if (down & KEY_B) {
		sound_play(SOUND_CANCEL);
		back();
		return 0;
	}
	if (view != UNITY && !roe)
		return 0;
	if (view == GUIDE) {
		guide_input(down);
		return 0;
	}
	list = list_of();
	if (view == HOME)
		find_current();
	n = view == UNITY ? unity_rows() : list_rows();
	chosen = down & KEY_A;
	/* a touch picks a row, and a second on it chooses it */
	if (down & KEY_TOUCH) {
		k = page_row_at(touch_y, n, top[list]);
		if (k >= 0 && k == at[list]) {
			chosen = true;
		} else if (k >= 0) {
			sound_play(SOUND_MOVE);
			at[list] = k;
		}
	}
	was = at[list];
	list_move(down, n, PAGE_ROWS, &at[list], &top[list]);
	if (at[list] != was)
		sound_play(SOUND_MOVE);
	if (!chosen || at[list] >= n)
		return 0;
	sound_play(SOUND_CONFIRM);
	if (view == UNITY)
		return unity_choose(at[list]);
	roe_choose(at[list]);
	return 0;
}

static void draw_guide(void)
{
	if (roe->shown != zone->roe_changes)
		write_guide();
	page_window("Records", "");
	page_wrap(GUIDE_Y, roe->title_rows, 0, roe->title, GOLD);
	page_wrap(GUIDE_Y + roe->title_rows, GUIDE_ROWS - roe->title_rows,
		  roe->skip, roe->body, WHITE);
	page_keys(guide_keys());
}

static void draw_unity(void)
{
	static const char *const title[] = { "Unity", "Unity Information",
					     "Ranking Information",
					     "Last Week's Ranking",
					     "This Week's Ranking" };

	page_list(title[unity_view], NULL, unity_rows(), at[3], top[3],
		  unity_row, NULL,
		  unity_view == UNITY_INFO ? "A chat on or off  B back" :
		  unity_view >= UNITY_LAST ? "B back" :
					     "A choose  B back");
}

void records_draw(struct xi_zone *z)
{
	zone = z;
	if (!zone || view == SHUT)
		return;
	if (view == UNITY) {
		draw_unity();
		return;
	}
	if (!roe) {
		page_list("Records", NULL, 0, 0, 0, roe_row,
			  "No chronicle_roe.bin", "B back");
		return;
	}
	if (view == GUIDE) {
		draw_guide();
		return;
	}
	if (view == HOME)
		find_current();
	page_list(
		view == HOME ?
			"Records" :
			text(word(view == SUBS ? cat_at(cat) : sub_at(sub), 0)),
		NULL, list_rows(), at[list_of()], top[list_of()], roe_row,
		"None", "A open  B back  X close");
}

/* a set objective's progress, as the game says it */
static const char *records_news(int id, u32 count)
{
	static char line[96];
	u8 rec[RECORD];
	char name[NAME];
	FILE *f = open_file();
	u8 h[20];
	u32 bytes, goal = 0;

	snprintf(name, sizeof(name), "an objective");
	if (f && read_head(f, h, &bytes) &&
	    !fseek(f, 20 + bytes + RECORD * id, SEEK_SET) &&
	    fread(rec, 1, RECORD, f) == RECORD) {
		goal = word(rec, 8);
		read_text(f, 20 + bytes + RECORDS * RECORD, word(rec, 0), name,
			  sizeof(name));
	}
	if (f)
		fclose(f);
	snprintf(line, sizeof(line), "Records of Eminence: %s (%lu/%lu)", name,
		 (unsigned long)count, (unsigned long)goal);
	return line;
}

void records_poll(const struct xi_zone *z)
{
	static u32 last[30];
	static bool primed;
	int i;

	if (!z->logged_in)
		return;
	for (i = 0; i < 30; i++) {
		u32 now = z->roe_slot[i], was = last[i];

		last[i] = now;
		if (!primed || (now & 0xFFF) != (was & 0xFFF) ||
		    (now & 0xFFF) == 0 || now >> 12 <= was >> 12)
			continue;
		chat_line(0, records_news((int)(now & 0xFFF), now >> 12));
	}
	/* the first set of slots is the sign-in's, not news */
	if (z->roe_changes)
		primed = true;
}
