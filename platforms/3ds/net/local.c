/*
 * The offline server's side of the client (local.h). The server's own
 * functions are weak: a build without the xilocal library links, and
 * local_available() says so.
 */
#include "local.h"

#include "account.h"
#include "card.h"
#include "../datadir.h"

#include <3ds.h>
#include <errno.h>

#include <stdio.h>
#include <string.h>
#include <sys/iosupport.h>
#include <unistd.h>

/* weak, so absent when the server is not linked */
#pragma weak xi_local_answer
#pragma weak xi_local_ask
#pragma weak xi_local_dialogue
#pragma weak xi_local_sql
#pragma weak xi_local_start
#pragma weak xi_local_state
#pragma weak xi_local_status

int local_available(void)
{
	bool n3ds = false;
	FILE *f;

	if (!xi_local_start)
		return 0;
	/* the server and the game together need a New 3DS's memory */
	APT_CheckNew3DS(&n3ds);
	if (!n3ds)
		return 0;
	/* a card half put in place by its update holds two releases' files */
	if (card_unfinished(LOCAL_DIR))
		return 0;
	f = fopen(LOCAL_DIR "/xi.bundle", "rb");
	if (!f)
		return 0;
	fclose(f);
	return 1;
}

static bool started;
/* the data set the servers were started for */
static char dialogue_set[16];

/*
 * A zone's dialogue file, for the server threads. It does not use
 * data_path(), whose set the game thread changes.
 */
static int dialogue_path(int zone, char *out, size_t n)
{
	FILE *f;

	if (dialogue_set[0]) {
		snprintf(out, n, DATA_DIR "/sets/%s/zones/%d.msg", dialogue_set,
			 zone);
		f = fopen(out, "rb");
		if (f) {
			fclose(f);
			return 1;
		}
	}
	snprintf(out, n, DATA_DIR "/zones/%d.msg", zone);
	return 1;
}

int local_start(const char *set, int match)
{
	if (!started) {
		snprintf(dialogue_set, sizeof(dialogue_set), "%s", set);
		if (match && xi_local_dialogue)
			xi_local_dialogue(dialogue_path);
	}
	if (!xi_local_start || !xi_local_start(LOCAL_DIR))
		return 0;
	started = true;
	return 1;
}

int local_sql(const char *sql, int (*row)(void *, int, char **, char **),
	      void *user)
{
	return xi_local_sql &&
	       xi_local_sql(LOCAL_DIR "/xi.sqlite", sql, row, user);
}

int local_ask(const char *request, char *reply, size_t n, void (*wait)(void))
{
	int got;

	if (!xi_local_ask || started || !xi_local_ask(LOCAL_DIR, request))
		return 0;
	while (!(got = xi_local_answer(reply, n)))
		wait();
	return got > 0;
}

/*
 * The id the login server will give the next account it makes: the same
 * rule as LOGIN_CREATE in its auth_session.cpp. Ids from 21000000 are
 * Forever Offline's bots.
 */
#define NEXT_ID                                               \
	"(SELECT MAX(1000, COALESCE(MAX(id), 0) + 1) FROM " \
	"accounts WHERE id < 21000000)"

/*
 * Whether the account file is there but the card refuses to open it. It
 * must not count as missing, or a new account would take its place.
 */
static int account_refused(const char *path)
{
	FILE *f = fopen(path, "rb");

	if (!f)
		return errno != ENOENT;
	fclose(f);
	return 0;
}

void local_keep_save(const char *path)
{
	char user[64] = { 0 }, password[64] = { 0 };
	char sql[320];
	int have;

	if (started)
		return;
	have = account_load(path, user, sizeof(user), password,
			    sizeof(password));
	memset(password, 0, sizeof(password));
	if (!have && account_refused(path))
		return;
	if (have && (strncmp(user, "player", 6) || !user[6]))
		return;
	/*
	 * The characters of "player" go to the account named "playerxxxx"
	 * that took over. Where the database has none, as without an account
	 * file or with a save put back from a copy, they wait under the id
	 * the sign-in's new account will get. "player" itself must stay:
	 * a trigger deletes an account's characters with it, and its id
	 * counts for the next one.
	 */
	snprintf(sql, sizeof(sql),
		 "UPDATE chars SET accid=COALESCE("
		 "(SELECT id FROM accounts WHERE login='%s')," NEXT_ID ")"
		 " WHERE accid=(SELECT id FROM accounts WHERE login='player')",
		 user);
	local_sql(sql, NULL, NULL);
}

int local_started(void)
{
	return started;
}

int local_set_fits(const char *set)
{
	return !started || !strcmp(set, dialogue_set);
}

/* libctru's last step of a normal exit, which no header declares */
extern void (*__system_retAddr)(void);

/* longer than the longest single card call, so those under way end */
#define CARD_REST_NS 300000000LL
#define MOST_FILES 1024 /* the C library's own limit */

/* Holds a server thread at its next card call until the process ends. */
static void park(void)
{
	for (;;)
		svcSleepThread(1000000000LL);
}

static int park_open(struct _reent *r, void *file, const char *path, int flags,
		     int mode)
{
	park();
	return -1;
}

static int park_fd(struct _reent *r, void *fd)
{
	park();
	return -1;
}

static ssize_t park_write(struct _reent *r, void *fd, const char *p, size_t n)
{
	park();
	return -1;
}

static ssize_t park_read(struct _reent *r, void *fd, char *p, size_t n)
{
	park();
	return -1;
}

static off_t park_seek(struct _reent *r, void *fd, off_t pos, int dir)
{
	park();
	return -1;
}

static int park_fstat(struct _reent *r, void *fd, struct stat *st)
{
	park();
	return -1;
}

static int park_stat(struct _reent *r, const char *path, struct stat *st)
{
	park();
	return -1;
}

static int park_path(struct _reent *r, const char *path)
{
	park();
	return -1;
}

static int park_truncate(struct _reent *r, void *fd, off_t size)
{
	park();
	return -1;
}

/*
 * Closes every file on the card before the program ends. The server threads
 * still run, and would fail on a file closed under them, so they are held
 * at their next card call first.
 */
static void close_card(void)
{
	static devoptab_t parked;
	int dev = FindDevice("sdmc:");
	const devoptab_t *card;

	if (dev < 0)
		return;
	card = devoptab_list[dev];
	parked = *card;
	parked.open_r = park_open;
	parked.close_r = park_fd;
	parked.write_r = park_write;
	parked.read_r = park_read;
	parked.seek_r = park_seek;
	parked.fstat_r = park_fstat;
	parked.stat_r = park_stat;
	parked.lstat_r = park_stat;
	parked.unlink_r = park_path;
	parked.ftruncate_r = park_truncate;
	parked.fsync_r = park_fd;
	devoptab_list[dev] = &parked;
	svcSleepThread(CARD_REST_NS);
	for (int fd = STDERR_FILENO + 1; fd < MOST_FILES; ++fd) {
		__handle *h = __get_handle(fd);

		if (h && h->device == (unsigned int)dev)
			card->close_r(_REENT, h->fileStruct);
	}
}

void local_quit(void)
{
	if (!started)
		return;
	close_card();
	/*
	 * aptExit() only prepares the close. The call it leaves in
	 * __system_retAddr does it. Without that call the console takes the
	 * end for a crash and restarts.
	 */
	aptExit();
	if (__system_retAddr)
		__system_retAddr();
	svcExitProcess();
}

int local_state(void)
{
	int s = xi_local_state ? xi_local_state() : -1;

	return s == 2 ? 1 : s == 1 ? 0 : -1;
}

const char *local_status(void)
{
	return xi_local_status ? xi_local_status() : "not in this build";
}

void local_address(struct xi_server *s)
{
	s->ip = 0x7F000001;
	s->auth_port = 57231;
	s->data_port = 57230;
	s->view_port = 57001;
	s->plain = 1;
}

int local_account(const char *path, char *user, size_t usern, char *password,
		  size_t passwordn)
{
	static const char digits[] = "0123456789abcdef";
	u8 random[12];

	if (account_load(path, user, usern, password, passwordn))
		return 1;
	if (account_refused(path))
		return 0;
	/* the first offline game: a name and a password no one types */
	snprintf(user, usern, "player");
	if (passwordn < 2 * sizeof(random) + 1)
		return 0;
	PS_GenerateRandomBytes(random, sizeof(random));
	for (size_t i = 0; i < sizeof(random); ++i) {
		password[2 * i] = digits[random[i] >> 4];
		password[2 * i + 1] = digits[random[i] & 15];
	}
	password[2 * sizeof(random)] = 0;
	return account_save(path, user, password);
}
