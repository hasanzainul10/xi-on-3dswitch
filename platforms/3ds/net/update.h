/*
 * The app's update channel (tools/update3ds.py): a release on GitHub with
 * a fixed tag, holding update.json and its signature. The signature, made
 * with a key only the release tool has, is what the app trusts, as the
 * 3DS can check no web server's certificate.
 */
#pragma once

#include <stddef.h>

#define UPDATE_NOTES 8192

/* the app's file in a release */
struct update_app {
	char url[256];
	long long size;
	char sha256[65];
	char card[16]; /* its offline card's folder, or "" */
};

/* an offline card's zip and its listing */
struct update_card {
	char zip[256];
	long long zip_size;
	char zip_sha256[65]; /* "" when the channel does not say */
	char list[256];
	long long list_size;
	char list_sha256[65];
	long long files, bytes;
	char save[64];
	int save_version;
};

struct update_info {
	char release[32];
	int number; /* the release as a number: 3ds-v0.8.1 is 801 */
	int data; /* the data format its app reads (data_format.h) */
	int has_app, has_card;
	struct update_app app;
	struct update_card card;
	/* what is new, in lines, without the markdown's marks */
	char notes[UPDATE_NOTES];
};

/* the channel's tag: the testing builds' or the stable ones' */
const char *update_channel(int testing);
/*
 * The channel's latest release, signed, and what it has for app ("offline",
 * "offline-fo" or "3dsx"); 1, or 0 with a message
 */
int update_check(int testing, const char *app, struct update_info *u,
		 char *err, size_t errn);
/* how much of total is fetched so far, for a progress line */
typedef void (*update_progress)(long long done, long long total);
/*
 * a's file fetched and checked against its sha256: a CIA installed into
 * the system, or a .3dsx put over path (path NULL for a CIA). Nothing is
 * changed unless the whole file arrives with the right hash. 1, or 0 with
 * a message.
 */
int update_install(const struct update_app *a, const char *path,
		   update_progress progress, char *err, size_t errn);
/* release's number, as update.json gives it: 3ds-vA.B.C is A*10000+B*100+C */
int update_number(const char *release);
