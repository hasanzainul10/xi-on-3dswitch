/*
 * The offline card's update from the channel (update.h): only the files
 * that changed, taken out of the release's card zip by range requests.
 *
 * The card's own listing, card.list, says what it holds. The builder
 * writes it. Older builders left only card.sha256, the sha256 of the card
 * zip they unpacked: when it is the release's, the release's listing is
 * the card's. With neither, every file is hashed once. Changed files are
 * fetched beside their old ones as .new, each checked against its
 * sha256, so the card stays whole while they come. Then a list of the
 * moves (card.todo) is written and carried out. Until that is done,
 * card.update says so and the offline server does not start; an
 * interrupted move list finishes at the next start, with no network.
 *
 * The save (xi.sqlite) is never written over. When the release's save is
 * of another format (save.version), the old one with its -wal and -shm
 * files is moved aside as xi.sqlite.oldN, and the release's empty one
 * takes its place.
 */
#pragma once

#include "update.h"

struct card_job;

struct card_plan {
	int files; /* files to fetch */
	long long bytes; /* their packed size: what is downloaded */
	int gone; /* files the release no longer has */
	int save_aside; /* 1 when the save is of another format */
	int current; /* 1 when the card already is the release's */
};

/*
 * The card's folder root/folder against c: c's listing fetched (or the
 * one kept from an earlier try) and compared with the card. NULL with a
 * message, or a job for card_apply and card_free.
 */
struct card_job *card_plan(const struct update_card *c, const char *root,
			   const char *folder, struct card_plan *p,
			   update_progress progress, char *err, size_t errn);
/* the job's files fetched and put in place; 1, or 0 with a message */
int card_apply(struct card_job *j, update_progress progress, char *err,
	       size_t errn);
void card_free(struct card_job *j);
/* 1 while dir's update has moves left: the server must not start */
int card_unfinished(const char *dir);
/* dir's moves left carried out; 1, or 0 with a message */
int card_finish(const char *dir, char *err, size_t errn);
