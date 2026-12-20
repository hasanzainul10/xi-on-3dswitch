/*
 * The offline server inside the 3DS app, for "Play offline": LandSandBoat
 * built for the 3DS (the xilocal library of the xi3ds-lsb fork, linked
 * only by tools/build_3ds.py's offline CIA). Without it, local_available()
 * is 0 and Play offline opens the viewer as before.
 *
 * The servers run on their own threads from LOCAL_DIR and listen on
 * 127.0.0.1: auth 57231, data 57230, view 57001; their lobby speaks no TLS.
 * A profile whose server is LOCAL_SERVER signs in to them.
 */
#pragma once

#include "xinet.h"

/*
 * A build that links another server (tools/build_3ds.py cia offline-fo)
 * names its own card folder and its own profile server name, so the two
 * titles' offline profiles stay apart, and the label and data set of that
 * profile.
 */
#ifndef LOCAL_DIR
#define LOCAL_DIR "sdmc:/3ds/xiserver"
#endif
#ifndef LOCAL_SERVER
#define LOCAL_SERVER "local"
#endif
#ifndef LOCAL_LABEL
#define LOCAL_LABEL "Offline (this 3DS)"
#endif
#ifndef LOCAL_SET
#define LOCAL_SET ""
#endif

/*
 * The server's own functions (xilocal.h, of the xi3ds-lsb fork). Only
 * local.c calls them, through the local_ functions below.
 */
void xi_local_dialogue(int (*path)(int zone, char *out, size_t n));
int xi_local_start(const char *dir);
int xi_local_sql(const char *path, const char *sql,
		 int (*row)(void *, int, char **, char **), void *user);
int xi_local_state(void);
const char *xi_local_status(void);
int xi_local_ask(const char *dir, const char *line);
int xi_local_answer(char *out, size_t n);

/* Whether this build has the server and the card has its data. */
int local_available(void);

/*
 * Starts the servers: 1, or 0 when they cannot start. Their text numbers
 * follow the dialogue files of the named data set ("" for the main one),
 * unless match is 0: then they stay as the server has them, and no
 * zone pays the time of matching them.
 */
int local_start(const char *set, int match);

/*
 * Runs an SQL statement on the offline database (xi_local_sql): 1, or 0
 * when it cannot, as once the servers run. row gets each result row.
 */
/*
 * Before the world starts: when this console has no password for the
 * offline account, hands the old account's characters to the one that
 * will be made, so the save is not lost.
 */
void local_keep_save(const char *path);

int local_sql(const char *sql, int (*row)(void *, int, char **, char **),
	      void *user);

/*
 * One request line to the Forever Offline service (xifo.h), answered from
 * the offline database while the servers have not started: a visit to a
 * friend's world needs no world here. wait runs until the answer comes,
 * so the screen keeps drawing. 1 with the answer line in reply, or 0 when
 * it cannot be asked, as once the servers run.
 */
int local_ask(const char *request, char *reply, size_t n, void (*wait)(void));

/* 1 once the servers were started. */
int local_started(void);

/* 0 when the servers were started for another data set than set. */
int local_set_fits(const char *set);

/*
 * The program's last call. Once the servers were started it ends the
 * process here: their threads never stop, and returning from main would
 * destroy what they use.
 */
void local_quit(void);

/* 1 when they are ready, 0 while they start, -1 when they stopped. */
int local_state(void);

/* What they are doing, a line for the screen. */
const char *local_status(void);

/* The offline server's address and ports. */
void local_address(struct xi_server *s);

/*
 * The local account's name and password: the ones kept in path, or new
 * ones, kept there. 1, or 0 when none can be kept.
 */
int local_account(const char *path, char *user, size_t usern, char *password,
		  size_t passwordn);
