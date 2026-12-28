/* The offline card's update of card.h */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <psa/crypto.h>

#include "card.h"
#include "https.h"
#include "inflate.h"

#define LIST_MAGIC "xi3ds-card"
/* a packed file up to this size is kept in memory as it comes */
#define MEM_MOST (1024 * 1024)
/* the memory one request may hold, and the gap it may read past */
#define GROUP_MEM (4 * 1024 * 1024)
#define GAP (64 * 1024)
#define TABLE (1 << 16)
#define IO_BUF (64 * 1024)
/* opening a file takes about as long as reading this many bytes */
#define OPEN_COST (32 * 1024)

enum { KEEP, FETCH, READY };

struct entry {
	const char *sha, *path; /* path is from the card's root */
	long long size, off, packed;
	unsigned char method, todo;
	unsigned char *mem; /* the packed bytes, while they come */
	FILE *z; /* or their file, for a large one */
};

/* a listing's text, its entries, and a table of them by path */
struct listing {
	char *text;
	struct entry *e;
	int n;
	int *table;
};

struct card_job {
	char root[64], folder[32], dir[128];
	struct update_card c;
	struct listing now, was; /* the release's; the card's own */
	int save_aside;
	long long done, total; /* for the progress */
};

static int exists(const char *path)
{
	struct stat st;

	return !stat(path, &st);
}

static long long size_of(const char *path)
{
	struct stat st;

	return stat(path, &st) ? -1 : (long long)st.st_size;
}

static char *read_all(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	long long n = size_of(path);
	char *p;

	if (!f)
		return NULL;
	p = n >= 0 ? malloc((size_t)n + 1) : NULL;
	if (!p || fread(p, 1, (size_t)n, f) != (size_t)n) {
		free(p);
		fclose(f);
		return NULL;
	}
	fclose(f);
	p[n] = 0;
	if (len)
		*len = (size_t)n;
	return p;
}

/* p written as path, through path.part, so a cut leaves the old one */
static int write_all(const char *path, const void *p, size_t n)
{
	char part[300];
	FILE *f;
	int ok;

	snprintf(part, sizeof(part), "%s.part", path);
	f = fopen(part, "wb");
	if (!f)
		return 0;
	ok = fwrite(p, 1, n, f) == n;
	ok = !fclose(f) && ok;
	if (ok) {
		remove(path);
		ok = !rename(part, path);
	}
	if (!ok)
		remove(part);
	return ok;
}

static void hex_of(const unsigned char *d, char *hex)
{
	for (int i = 0; i < 32; ++i)
		snprintf(hex + 2 * i, 3, "%02x", d[i]);
}

static int sha_buf(const void *p, size_t n, char *hex)
{
	unsigned char d[32];
	size_t got;

	if (psa_hash_compute(PSA_ALG_SHA_256, p, n, d, sizeof(d), &got) !=
	    PSA_SUCCESS)
		return 0;
	hex_of(d, hex);
	return 1;
}

/*
 * whether the file at path is e's, by size and sha256. It is opened once:
 * on the 3DS an open costs more than reading a small file, and stat is
 * an open too.
 */
static int file_is(const char *path, const struct entry *e, unsigned char *buf)
{
	psa_hash_operation_t h = psa_hash_operation_init();
	unsigned char d[32];
	char hex[65];
	FILE *f = fopen(path, "rb");
	struct stat st;
	size_t n;
	int ok;

	if (!f)
		return 0;
	ok = !fstat(fileno(f), &st) && (long long)st.st_size == e->size &&
	     psa_hash_setup(&h, PSA_ALG_SHA_256) == PSA_SUCCESS;
	while (ok && (n = fread(buf, 1, IO_BUF, f)) > 0)
		ok = psa_hash_update(&h, buf, n) == PSA_SUCCESS;
	ok = ok && !ferror(f) &&
	     psa_hash_finish(&h, d, sizeof(d), &n) == PSA_SUCCESS;
	fclose(f);
	psa_hash_abort(&h);
	if (!ok)
		return 0;
	hex_of(d, hex);
	return !strcmp(hex, e->sha);
}

static unsigned int hash_path(const char *s)
{
	unsigned int h = 2166136261u;

	while (*s)
		h = (h ^ (unsigned char)*s++) * 16777619u;
	return h;
}

static struct entry *find(const struct listing *l, const char *path)
{
	if (!l->table)
		return NULL;
	for (unsigned int i = hash_path(path) & (TABLE - 1);;
	     i = (i + 1) & (TABLE - 1)) {
		int k = l->table[i];

		if (k < 0)
			return NULL;
		if (!strcmp(l->e[k].path, path))
			return &l->e[k];
	}
}

static void listing_free(struct listing *l)
{
	free(l->text);
	free(l->e);
	free(l->table);
	memset(l, 0, sizeof(*l));
}

/*
 * text, a listing of folder (tools/update3ds.py's), taken apart in place:
 * "xi3ds-card 1 <folder> <n>", then a line a file:
 * "<sha256> <size> <offset> <packed> <method> <path>". 1, or 0 with l
 * emptied when it is not one.
 */
static int listing_parse(struct listing *l, char *text, const char *folder)
{
	char magic[16], name[32], *p, *nl;
	int version, n;
	size_t flen = strlen(folder);

	memset(l, 0, sizeof(*l));
	l->text = text;
	if (sscanf(text, "%15s %d %31s %d", magic, &version, name, &n) != 4 ||
	    strcmp(magic, LIST_MAGIC) || version != 1 ||
	    strcmp(name, folder) || n <= 0 || n > TABLE / 2)
		goto bad;
	l->e = calloc((size_t)n, sizeof(*l->e));
	l->table = malloc(TABLE * sizeof(*l->table));
	if (!l->e || !l->table)
		goto bad;
	memset(l->table, 0xff, TABLE * sizeof(*l->table));
	p = strchr(text, '\n');
	for (int k = 0; k < n; ++k) {
		struct entry *e = &l->e[k];
		char *f[6];
		unsigned int i;

		if (!p)
			goto bad;
		++p;
		nl = strchr(p, '\n');
		if (nl)
			*nl = 0;
		for (int w = 0; w < 6; ++w) {
			f[w] = p;
			p += strcspn(p, w < 5 ? " " : "");
			if (w < 5) {
				if (!*p)
					goto bad;
				*p++ = 0;
			}
		}
		p = nl;
		e->sha = f[0];
		e->size = atoll(f[1]);
		e->off = atoll(f[2]);
		e->packed = atoll(f[3]);
		e->method = (unsigned char)atoi(f[4]);
		e->path = f[5];
		if (strlen(e->sha) != 64 ||
		    (e->method != 0 && e->method != 8) ||
		    strncmp(e->path, folder, flen) || e->path[flen] != '/' ||
		    strstr(e->path, "/../") || strstr(e->path, "/./") ||
		    !strcmp(e->path + strlen(e->path) - 3, "/.."))
			goto bad;
		for (i = hash_path(e->path) & (TABLE - 1); l->table[i] >= 0;
		     i = (i + 1) & (TABLE - 1))
			;
		l->table[i] = k;
	}
	l->n = n;
	return 1;
bad:
	l->text = NULL;
	listing_free(l);
	return 0;
}

static void path_at(const struct card_job *j, const char *rel,
		    const char *tail, char *out, size_t n)
{
	snprintf(out, n, "%s/%s%s", j->root, rel, tail);
}

/* the folders above path made; the last one made is remembered */
static void make_dirs(char *path)
{
	static char last[256];
	char *slash = strrchr(path, '/');

	if (!slash)
		return;
	*slash = 0;
	if (strcmp(last, path)) {
		/* past "sdmc:/" */
		for (char *c = strchr(path + 6, '/'); c;
		     c = strchr(c + 1, '/')) {
			*c = 0;
			mkdir(path, 0777);
			*c = '/';
		}
		mkdir(path, 0777);
		snprintf(last, sizeof(last), "%s", path);
	}
	*slash = '/';
}

/* ---- the journal: card.update, "<listing's sha256> <phase>" ---------- */

static int journal_read(const char *dir, char *sha, char *phase)
{
	char path[160];
	FILE *f;
	int ok;

	snprintf(path, sizeof(path), "%s/card.update", dir);
	f = fopen(path, "r");
	if (!f)
		return 0;
	ok = fscanf(f, "%64s %15s", sha, phase) == 2;
	fclose(f);
	return ok;
}

static int journal_write(const char *dir, const char *sha, const char *phase)
{
	char path[160], line[96];
	int n = snprintf(line, sizeof(line), "%s %s\n", sha, phase);

	snprintf(path, sizeof(path), "%s/card.update", dir);
	return write_all(path, line, (size_t)n);
}

int card_unfinished(const char *dir)
{
	char sha[65], phase[16];

	return journal_read(dir, sha, phase) && strcmp(phase, "get");
}

/* ---- planning --------------------------------------------------------- */

static int save_version(const char *dir)
{
	char path[160];
	char *t;
	int v;

	snprintf(path, sizeof(path), "%s/save.version", dir);
	t = read_all(path, NULL);
	v = t ? atoi(t) : 1;
	free(t);
	return v > 0 ? v : 1;
}

/* the release's listing: the card's own, an earlier try's, or fetched */
static char *release_listing(struct card_job *j, char *err, size_t errn)
{
	char path[160], hex[65];
	struct https h = { 0 };
	size_t n = 0;
	char *t;
	long long got;

	/* the last path is where a fetched one goes */
	for (int k = 0; k < 2; ++k) {
		snprintf(path, sizeof(path), "%s/card.list%s", j->dir,
			 k ? ".new" : "");
		t = read_all(path, &n);
		if (t && sha_buf(t, n, hex) && !strcmp(hex, j->c.list_sha256))
			return t;
		free(t);
	}
	if (j->c.list_size <= 0 || j->c.list_size > 16 * 1024 * 1024) {
		snprintf(err, errn, "The card's listing has a wrong size.");
		return NULL;
	}
	t = malloc((size_t)j->c.list_size + 1);
	if (!t) {
		snprintf(err, errn, "out of memory");
		return NULL;
	}
	got = https_get_buf(&h, j->c.list, t, (size_t)j->c.list_size, err,
			    errn);
	https_close(&h);
	if (got != j->c.list_size || !sha_buf(t, (size_t)got, hex) ||
	    strcmp(hex, j->c.list_sha256)) {
		if (got >= 0)
			snprintf(err, errn, "The card's listing came damaged.");
		free(t);
		return NULL;
	}
	t[got] = 0;
	write_all(path, t, (size_t)got);
	return t;
}

static int is_save(const struct card_job *j, const struct entry *e)
{
	return !strcmp(e->path, j->c.save);
}

/*
 * 1 when the builder's mark, card.sha256, says it put this very release's
 * zip on the card. It writes the mark last, once every file is there.
 */
static int is_marked(const struct card_job *j)
{
	char path[160], sha[65];
	FILE *f;
	int ok;

	if (!j->c.zip_sha256[0] || card_unfinished(j->dir))
		return 0;
	snprintf(path, sizeof(path), "%s/card.sha256", j->dir);
	f = fopen(path, "r");
	if (!f)
		return 0;
	ok = fscanf(f, "%64s", sha) == 1 && !strcmp(sha, j->c.zip_sha256);
	fclose(f);
	return ok;
}

struct card_job *card_plan(const struct update_card *c, const char *root,
			   const char *folder, struct card_plan *p,
			   update_progress progress, char *err, size_t errn)
{
	struct card_job *j = calloc(1, sizeof(*j));
	unsigned char *buf = malloc(IO_BUF);
	char path[300], jsha[65], phase[16];
	char *text;
	int resume, version, marked;

	memset(p, 0, sizeof(*p));
	if (!j || !buf || psa_crypto_init() != PSA_SUCCESS) {
		snprintf(err, errn, "out of memory");
		goto fail;
	}
	if (strlen(root) >= sizeof(j->root) ||
	    strlen(folder) >= sizeof(j->folder)) {
		snprintf(err, errn, "The card's folder name is too long.");
		goto fail;
	}
	j->c = *c;
	snprintf(j->root, sizeof(j->root), "%s", root);
	snprintf(j->folder, sizeof(j->folder), "%s", folder);
	snprintf(j->dir, sizeof(j->dir), "%s/%s", root, folder);
	if (!j->c.save[0])
		snprintf(j->c.save, sizeof(j->c.save), "%s/xi.sqlite", folder);
	text = release_listing(j, err, errn);
	if (!text)
		goto fail;
	if (!listing_parse(&j->now, text, folder)) {
		free(text);
		snprintf(err, errn, "The card's listing is not one.");
		goto fail;
	}
	snprintf(path, sizeof(path), "%s/card.list", j->dir);
	text = read_all(path, NULL);
	if (text && !listing_parse(&j->was, text, folder))
		free(text);
	resume = journal_read(j->dir, jsha, phase) &&
		 !strcmp(jsha, c->list_sha256);
	path_at(j, j->c.save, "", path, sizeof(path));
	version = c->save_version > 0 ? c->save_version : 1;
	j->save_aside = exists(path) && save_version(j->dir) != version;
	marked = !j->was.n && is_marked(j);
	if (!j->was.n && !marked) {
		for (int k = 0; k < j->now.n; ++k)
			j->total += j->now.e[k].size + OPEN_COST;
	}
	for (int k = 0; k < j->now.n; ++k) {
		struct entry *e = &j->now.e[k], *w;

		path_at(j, e->path, "", path, sizeof(path));
		if (is_save(j, e)) {
			e->todo = !exists(path) || j->save_aside ? FETCH : KEEP;
		} else if (j->was.n) {
			w = find(&j->was, e->path);
			e->todo = w && w->size == e->size &&
						  !strcmp(w->sha, e->sha) ?
					  KEEP :
					  FETCH;
		} else if (marked) {
			e->todo = KEEP;
		} else {
			/* nothing says what the card holds: hash its files */
			e->todo = file_is(path, e, buf) ? KEEP : FETCH;
			j->done += e->size + OPEN_COST;
			if (progress)
				progress(j->done, j->total);
		}
		if (e->todo == FETCH && resume) {
			path_at(j, e->path, ".new", path, sizeof(path));
			if (file_is(path, e, buf))
				e->todo = READY;
		}
		if (e->todo == FETCH) {
			++p->files;
			p->bytes += e->packed;
		}
	}
	for (int k = 0; k < j->was.n; ++k)
		if (!find(&j->now, j->was.e[k].path) &&
		    strcmp(j->was.e[k].path, j->c.save))
			++p->gone;
	p->save_aside = j->save_aside;
	p->current = !p->files && !p->gone && !p->save_aside;
	for (int k = 0; p->current && k < j->now.n; ++k)
		if (j->now.e[k].todo != KEEP)
			p->current = 0;
	if (p->current && !j->was.n) {
		/* the card is the release's: its listing makes the next check
		 * quick */
		card_apply(j, NULL, err, errn);
	}
	free(buf);
	return j;
fail:
	free(buf);
	card_free(j);
	return NULL;
}

void card_free(struct card_job *j)
{
	if (!j)
		return;
	listing_free(&j->now);
	listing_free(&j->was);
	free(j);
}

/* ---- fetching ---------------------------------------------------------- */

/* one request's files, in zip order, and where its bytes are */
struct fetch {
	struct card_job *j;
	struct entry **e;
	int n, at;
	long long pos; /* the zip offset of the next byte */
	update_progress progress;
	int ok;
};

static int fetch_sink(void *ctx, const void *p, size_t n)
{
	struct fetch *f = ctx;
	const unsigned char *b = p;
	long long start = f->pos, end = f->pos + (long long)n;

	f->pos = end;
	for (; f->at < f->n; ++f->at) {
		struct entry *e = f->e[f->at];
		long long from = e->off > start ? e->off : start;
		long long to = e->off + e->packed < end ? e->off + e->packed :
							   end;

		if (from < to) {
			const unsigned char *src = b + (from - start);
			size_t k = (size_t)(to - from);

			if (e->mem)
				memcpy(e->mem + (from - e->off), src, k);
			else if (fwrite(src, 1, k, e->z) != k)
				return f->ok = 0;
			f->j->done += (long long)k;
		}
		if (e->off + e->packed > end)
			break;
	}
	if (f->progress)
		f->progress(f->j->done, f->j->total);
	return 1;
}

struct mem_in {
	const unsigned char *p;
	long long n, at;
};

static int mem_get(void *ctx)
{
	struct mem_in *m = ctx;

	return m->at < m->n ? m->p[m->at++] : -1;
}

static int file_get(void *ctx)
{
	return getc((FILE *)ctx);
}

struct out {
	FILE *f;
	psa_hash_operation_t h;
	long long n;
};

static int out_put(void *ctx, const void *p, size_t n)
{
	struct out *o = ctx;

	o->n += (long long)n;
	return psa_hash_update(&o->h, p, n) == PSA_SUCCESS &&
	       fwrite(p, 1, n, o->f) == n;
}

/* e's packed bytes, come whole, unpacked into its .new and checked */
static int unpack(struct card_job *j, struct entry *e, unsigned char *window,
		  char *err, size_t errn)
{
	char path[300], zpath[300], hex[65];
	unsigned char d[32];
	struct out o = { .h = psa_hash_operation_init() };
	struct mem_in m = { e->mem, e->packed, 0 };
	size_t dn;
	long long got;
	int ok;

	path_at(j, e->path, ".new", path, sizeof(path));
	path_at(j, e->path, ".z", zpath, sizeof(zpath));
	if (e->z) {
		fclose(e->z);
		e->z = fopen(zpath, "rb");
		if (e->z)
			setvbuf(e->z, NULL, _IOFBF, IO_BUF);
	}
	make_dirs(path);
	o.f = fopen(path, "wb");
	ok = o.f && (e->mem || e->z) &&
	     psa_hash_setup(&o.h, PSA_ALG_SHA_256) == PSA_SUCCESS;
	if (ok && o.f)
		setvbuf(o.f, NULL, _IOFBF, IO_BUF);
	if (ok && e->method == 8) {
		got = e->mem ? inflate_raw(mem_get, &m, out_put, &o, window) :
			       inflate_raw(file_get, e->z, out_put, &o, window);
		ok = got == e->size;
	} else if (ok) {
		for (long long left = e->packed; ok && left > 0;) {
			size_t k = left < INFLATE_WINDOW ? (size_t)left :
							   INFLATE_WINDOW;

			if (e->mem)
				memcpy(window, e->mem + (e->packed - left), k);
			else
				ok = fread(window, 1, k, e->z) == k;
			ok = ok && out_put(&o, window, k);
			left -= (long long)k;
		}
		ok = ok && o.n == e->size;
	}
	ok = ok && psa_hash_finish(&o.h, d, sizeof(d), &dn) == PSA_SUCCESS;
	if (ok)
		hex_of(d, hex);
	psa_hash_abort(&o.h);
	if (o.f && fclose(o.f))
		ok = 0;
	if (e->z)
		fclose(e->z);
	e->z = NULL;
	free(e->mem);
	e->mem = NULL;
	remove(zpath);
	if (ok && strcmp(hex, e->sha))
		ok = 0;
	if (!ok) {
		remove(path);
		snprintf(err, errn, "%s came damaged.", e->path);
		return 0;
	}
	e->todo = READY;
	return 1;
}

/* the files of one request: a run in zip order with small gaps */
static int fetch_group(struct card_job *j, struct entry **g, int n,
		       struct https *h, update_progress progress,
		       unsigned char *window, char *err, size_t errn)
{
	struct fetch f = { j, g, n, 0, g[0]->off, progress, 1 };
	long long from = g[0]->off, to = g[n - 1]->off + g[n - 1]->packed - 1;
	long long before = j->done, got = -1;
	int ok = 1;

	for (int k = 0; k < n && ok; ++k) {
		char zpath[300];

		if (g[k]->packed <= MEM_MOST) {
			g[k]->mem = malloc(g[k]->packed ? g[k]->packed : 1);
			ok = g[k]->mem != NULL;
			continue;
		}
		path_at(j, g[k]->path, ".z", zpath, sizeof(zpath));
		make_dirs(zpath);
		g[k]->z = fopen(zpath, "wb");
		ok = g[k]->z != NULL;
		if (ok)
			setvbuf(g[k]->z, NULL, _IOFBF, IO_BUF);
	}
	/* the redirect's address first, then the zip's own once more */
	for (int tries = 0; ok && tries < 2 && got < 0; ++tries) {
		const char *url = !tries && h->url[0] ? h->url : j->c.zip;

		f.at = 0;
		f.pos = from;
		j->done = before;
		for (int k = 0; k < n; ++k)
			if (g[k]->z)
				rewind(g[k]->z);
		got = https_get(h, url, (uint64_t)from, (uint64_t)to,
				fetch_sink, &f, err, errn);
		if (got < 0)
			https_close(h);
	}
	ok = ok && f.ok && got == to - from + 1;
	for (int k = 0; k < n; ++k) {
		if (ok) {
			ok = unpack(j, g[k], window, err, errn);
			continue;
		}
		if (g[k]->z) {
			char zpath[300];

			fclose(g[k]->z);
			g[k]->z = NULL;
			path_at(j, g[k]->path, ".z", zpath, sizeof(zpath));
			remove(zpath);
		}
		free(g[k]->mem);
		g[k]->mem = NULL;
	}
	if (!ok && !err[0])
		snprintf(err, errn, "The card's files did not all come.");
	return ok;
}

/* the memory e's packed bytes take while they come */
static long long held(const struct entry *e)
{
	return e->packed <= MEM_MOST ? e->packed : 0;
}

static int by_offset(const void *a, const void *b)
{
	const struct entry *x = *(struct entry *const *)a;
	const struct entry *y = *(struct entry *const *)b;

	return (x->off > y->off) - (x->off < y->off);
}

static int fetch_all(struct card_job *j, update_progress progress,
		     char *err, size_t errn)
{
	struct entry **list = malloc((size_t)j->now.n * sizeof(*list));
	unsigned char *window = malloc(INFLATE_WINDOW);
	struct https h = { 0 };
	int n = 0, ok = list && window;

	if (!ok)
		snprintf(err, errn, "out of memory");
	j->done = 0;
	j->total = 0;
	for (int k = 0; ok && k < j->now.n; ++k) {
		struct entry *e = &j->now.e[k];

		if (e->todo != FETCH)
			continue;
		if (e->packed) {
			list[n++] = e;
			j->total += e->packed;
			continue;
		}
		/* an empty file asks for no bytes */
		e->mem = malloc(1);
		ok = e->mem && unpack(j, e, window, err, errn);
	}
	if (ok && n)
		qsort(list, (size_t)n, sizeof(*list), by_offset);
	for (int k = 0; ok && k < n;) {
		long long mem = held(list[k]);
		long long end = list[k]->off + list[k]->packed;
		int m = k + 1;

		while (m < n && list[m]->off >= end &&
		       list[m]->off - end <= GAP &&
		       mem + held(list[m]) <= GROUP_MEM) {
			mem += held(list[m]);
			end = list[m]->off + list[m]->packed;
			++m;
		}
		ok = fetch_group(j, list + k, m - k, &h, progress, window, err,
				 errn);
		k = m;
	}
	https_close(&h);
	free(window);
	free(list);
	return ok;
}

/* ---- putting in place -------------------------------------------------- */

/* the save and its journals moved aside as xi.sqlite.oldN */
static int save_aside(const char *save)
{
	char aside[320], from[320], to[340];
	static const char *const tails[] = { "", "-wal", "-shm" };

	if (!exists(save))
		return 1;
	for (int n = 1;; ++n) {
		snprintf(aside, sizeof(aside), "%s.old%d", save, n);
		if (!exists(aside))
			break;
	}
	for (int t = 0; t < 3; ++t) {
		snprintf(from, sizeof(from), "%s%s", save, tails[t]);
		snprintf(to, sizeof(to), "%s%s", aside, tails[t]);
		if (exists(from) && rename(from, to) && !t)
			return 0;
	}
	return 1;
}

/*
 * dir's card.todo carried out: "M <path>" puts path.new over path, "D
 * <path>" deletes path, "A <path>" moves the save at path aside (first,
 * and only while the journal says "aside"). Then the release's listing
 * becomes the card's, and the journal goes.
 */
int card_finish(const char *dir, char *err, size_t errn)
{
	char path[160], root[160], sha[65], phase[16], *todo, *line;
	char from[300], to[290];
	const char *slash = strrchr(dir, '/');
	int ok = 1;

	if (!journal_read(dir, sha, phase) || !strcmp(phase, "get"))
		return 1;
	snprintf(root, sizeof(root), "%.*s", slash ? (int)(slash - dir) : 0,
		 dir);
	snprintf(path, sizeof(path), "%s/card.todo", dir);
	todo = read_all(path, NULL);
	if (!todo) {
		snprintf(err, errn, "The update's list is lost: run the PC builder.");
		return 0;
	}
	for (line = strtok(todo, "\n"); line && ok; line = strtok(NULL, "\n")) {
		if (strlen(line) < 3)
			continue;
		snprintf(to, sizeof(to), "%s/%s", root, line + 2);
		if (line[0] == 'A') {
			if (!strcmp(phase, "aside")) {
				ok = save_aside(to) &&
				     journal_write(dir, sha, "put");
				snprintf(phase, sizeof(phase), "put");
			}
		} else if (line[0] == 'M') {
			snprintf(from, sizeof(from), "%s.new", to);
			if (exists(from)) {
				remove(to);
				ok = !rename(from, to);
			}
		} else if (line[0] == 'D') {
			remove(to);
		}
		if (!ok)
			snprintf(err, errn, "%s could not be replaced.", to);
	}
	free(todo);
	if (!ok)
		return 0;
	snprintf(from, sizeof(from), "%s/card.list.new", dir);
	snprintf(to, sizeof(to), "%s/card.list", dir);
	if (exists(from)) {
		remove(to);
		if (rename(from, to)) {
			snprintf(err, errn, "%s could not be replaced.", to);
			return 0;
		}
	}
	remove(path);
	snprintf(path, sizeof(path), "%s/card.update", dir);
	remove(path);
	return 1;
}

/* the moves for card.todo, as text */
static char *todo_text(struct card_job *j, size_t *len)
{
	size_t most = 64, n = 0;
	int scripts = 0;
	char *t, line[300];

	for (int k = 0; k < j->now.n; ++k)
		most += strlen(j->now.e[k].path) + 4;
	for (int k = 0; k < j->was.n; ++k)
		most += strlen(j->was.e[k].path) + 4;
	most += strlen(j->c.save) + strlen(j->folder) + 32;
	t = malloc(most);
	if (!t)
		return NULL;
	snprintf(line, sizeof(line), "%s/scripts/", j->folder);
	if (j->save_aside)
		n += (size_t)sprintf(t + n, "A %s\n", j->c.save);
	for (int k = 0; k < j->now.n; ++k) {
		const struct entry *e = &j->now.e[k];

		if (e->todo == KEEP)
			continue;
		n += (size_t)sprintf(t + n, "M %s\n", e->path);
		if (!strncmp(e->path, line, strlen(line)))
			scripts = 1;
	}
	for (int k = 0; k < j->was.n; ++k) {
		const char *path = j->was.e[k].path;

		if (!find(&j->now, path) && strcmp(path, j->c.save))
			n += (size_t)sprintf(t + n, "D %s\n", path);
	}
	/* the text numbers baked for the old scripts or save no longer fit */
	if (scripts || j->save_aside)
		n += (size_t)sprintf(t + n, "D %s/textmap.bin\n", j->folder);
	*len = n;
	return t;
}

int card_apply(struct card_job *j, update_progress progress, char *err,
	       size_t errn)
{
	char path[160];
	size_t n = 0;
	char *todo;
	int ok;

	err[0] = 0;
	if (!journal_write(j->dir, j->c.list_sha256, "get") ||
	    !fetch_all(j, progress, err, errn))
		return 0;
	err[0] = 0; /* a request that failed once and then came */
	todo = todo_text(j, &n);
	snprintf(path, sizeof(path), "%s/card.todo", j->dir);
	ok = todo && write_all(path, todo, n);
	free(todo);
	if (!ok ||
	    !journal_write(j->dir, j->c.list_sha256,
			   j->save_aside ? "aside" : "put")) {
		snprintf(err, errn, "The card could not be written.");
		return 0;
	}
	if (!card_finish(j->dir, err, errn))
		return 0;
	snprintf(path, sizeof(path), "%s/card.sha256", j->dir);
	if (j->c.zip_sha256[0]) {
		char line[80];
		int k = snprintf(line, sizeof(line), "%s\n", j->c.zip_sha256);

		write_all(path, line, (size_t)k);
	} else {
		/* the builder copies its card again rather than trust it */
		remove(path);
	}
	return 1;
}
