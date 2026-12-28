/* The update channel of update.h */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <3ds.h>
#include <psa/crypto.h>

#include "https.h"
#include "json.h"
#include "update.h"
#include "update_key.h"

#define REPO "https://github.com/hasanzainul10/xi-on-3dswitch"
#define JSON_MOST 32768
#define FORMAT 1
/* what is written to the card or to AM at a time */
#define CHUNK (256 * 1024)

const char *update_channel(int testing)
{
	return testing ? "3ds-channel-test" : "3ds-channel";
}

int update_number(const char *release)
{
	int a = 0, b = 0, c = 0;

	if (sscanf(release, "3ds-v%d.%d.%d", &a, &b, &c) < 2)
		return 0;
	return a * 10000 + b * 100 + c;
}

/* whether sig is the release tool's signature of the n bytes at j */
static int signed_by_us(const void *j, size_t n, const unsigned char *sig)
{
	psa_key_attributes_t at = PSA_KEY_ATTRIBUTES_INIT;
	psa_key_id_t key;
	psa_status_t s;

	if (psa_crypto_init() != PSA_SUCCESS)
		return 0;
	psa_set_key_type(&at,
			 PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
	psa_set_key_bits(&at, 256);
	psa_set_key_usage_flags(&at, PSA_KEY_USAGE_VERIFY_MESSAGE);
	psa_set_key_algorithm(&at, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
	if (psa_import_key(&at, xi_update_key, sizeof(xi_update_key), &key) !=
	    PSA_SUCCESS)
		return 0;
	s = psa_verify_message(key, PSA_ALG_ECDSA(PSA_ALG_SHA_256), j, n, sig,
			       64);
	psa_destroy_key(key);
	return s == PSA_SUCCESS;
}

/* key's object in j, copied into out; 0 when it has none or it is long */
static int object(const char *j, const char *key, char *out, size_t n)
{
	const char *p = json_find(j, key), *s;
	int depth = 0, quoted = 0;

	if (!p || *p != '{')
		return 0;
	for (s = p; *s; ++s) {
		if (quoted) {
			if (*s == '\\' && s[1])
				++s;
			else if (*s == '"')
				quoted = 0;
		} else if (*s == '"') {
			quoted = 1;
		} else if (*s == '{') {
			++depth;
		} else if (*s == '}' && !--depth) {
			break;
		}
	}
	if (!*s || (size_t)(s - p + 2) > n)
		return 0;
	memcpy(out, p, (size_t)(s - p + 1));
	out[s - p + 1] = 0;
	return 1;
}

static long long num(const char *j, const char *key)
{
	long long v;

	return json_int(j, key, &v) ? v : 0;
}

/* a \u escape's character, as the 3DS's font has it */
static char plain(unsigned int u)
{
	if (u >= 0x20 && u < 0x7f)
		return (char)u;
	if (u == 0x2013 || u == 0x2014 || u == 0x2022)
		return '-';
	if (u == 0x2018 || u == 0x2019)
		return '\'';
	if (u == 0x201c || u == 0x201d)
		return '"';
	return '?';
}

/*
 * The notes: the JSON string decoded with its line breaks, and the
 * markdown's emphasis, code marks, headings' hashes and links' addresses
 * taken out.
 */
static void read_notes(const char *j, char *out, size_t n)
{
	const char *p = json_find(j, "notes");
	size_t o = 0;
	int line_start = 1, in_link = 0, skip_url = 0;

	out[0] = 0;
	if (!p || *p != '"')
		return;
	for (++p; *p && *p != '"' && o + 1 < n; ++p) {
		char c = *p;

		if (c == '\\' && p[1]) {
			++p;
			if (*p == 'n') {
				c = '\n';
			} else if (*p == 'u' && strlen(p) >= 5) {
				char hex[5] = { p[1], p[2], p[3], p[4], 0 };

				c = plain((unsigned int)strtoul(hex, NULL, 16));
				p += 4;
			} else if (*p == 'r' || *p == 't') {
				continue;
			} else {
				c = *p;
			}
		} else if ((unsigned char)c >= 0x80) {
			/* UTF-8: one mark for the character's first byte */
			if (((unsigned char)c & 0xc0) == 0x80)
				continue;
			c = '?';
		}
		if (skip_url) {
			if (c == ')')
				skip_url = 0;
			continue;
		}
		if (line_start && c == '#') {
			while (p[1] == '#' || p[1] == ' ')
				++p;
			continue;
		}
		line_start = c == '\n';
		if (c == '*' || c == '`')
			continue;
		if (c == '[') {
			in_link = 1;
			continue;
		}
		if (c == ']' && in_link) {
			in_link = 0;
			if (p[1] == '(')
				skip_url = 1;
			continue;
		}
		out[o++] = c;
	}
	out[o] = 0;
}

static int read_app(const char *j, const char *app, struct update_app *a)
{
	char apps[4096], o[1024];

	if (!object(j, "apps", apps, sizeof(apps)) ||
	    !object(apps, app, o, sizeof(o)))
		return 0;
	json_str(o, "url", a->url, sizeof(a->url));
	a->size = num(o, "size");
	json_str(o, "sha256", a->sha256, sizeof(a->sha256));
	if (!json_str(o, "card", a->card, sizeof(a->card)))
		a->card[0] = 0;
	return a->url[0] && a->size > 0 && strlen(a->sha256) == 64;
}

static int read_card(const char *j, const char *folder, struct update_card *c)
{
	char cards[4096], o[1536], v[16];

	if (!object(j, "cards", cards, sizeof(cards)) ||
	    !object(cards, folder, o, sizeof(o)))
		return 0;
	json_str(o, "zip", c->zip, sizeof(c->zip));
	c->zip_size = num(o, "zip_size");
	if (!json_str(o, "zip_sha256", c->zip_sha256, sizeof(c->zip_sha256)))
		c->zip_sha256[0] = 0;
	json_str(o, "list", c->list, sizeof(c->list));
	c->list_size = num(o, "list_size");
	json_str(o, "list_sha256", c->list_sha256, sizeof(c->list_sha256));
	c->files = num(o, "files");
	c->bytes = num(o, "bytes");
	json_str(o, "save", c->save, sizeof(c->save));
	/* a number, or a number in a string */
	if (json_str(o, "save_version", v, sizeof(v)))
		c->save_version = atoi(v);
	else
		c->save_version = (int)num(o, "save_version");
	return c->zip[0] && c->list[0] && strlen(c->list_sha256) == 64;
}

int update_check(int testing, const char *app, struct update_info *u,
		 char *err, size_t errn)
{
	char url[160];
	unsigned char sig[64];
	struct https h = { 0 };
	char *j = malloc(JSON_MOST + 1);
	long long n;
	int ok = 0;

	memset(u, 0, sizeof(*u));
	if (!j) {
		snprintf(err, errn, "out of memory");
		return 0;
	}
	snprintf(url, sizeof(url), "%s/releases/download/%s/update.json", REPO,
		 update_channel(testing));
	n = https_get_buf(&h, url, j, JSON_MOST, err, errn);
	if (n >= 0) {
		j[n] = 0;
		err[0] = 0;
		snprintf(url, sizeof(url),
			 "%s/releases/download/%s/update.sig", REPO,
			 update_channel(testing));
		if (https_get_buf(&h, url, sig, sizeof(sig), err, errn) !=
		    (long long)sizeof(sig)) {
			if (!err[0])
				snprintf(err, errn, "update.sig is cut short");
			n = -1;
		}
	}
	https_close(&h);
	if (n < 0) {
		if (h.status == 404)
			snprintf(err, errn, "The %s channel has no release yet.",
				 testing ? "testing" : "stable");
	} else if (!signed_by_us(j, (size_t)n, sig)) {
		snprintf(err, errn, "The update is not signed by us: not used.");
	} else if (num(j, "format") != FORMAT) {
		snprintf(err, errn,
			 "The channel changed. Get the new app from the "
			 "release page by hand.");
	} else {
		json_str(j, "release", u->release, sizeof(u->release));
		u->number = (int)num(j, "number");
		u->data = (int)num(j, "data");
		u->has_app = read_app(j, app, &u->app);
		u->has_card = u->has_app && u->app.card[0] &&
			      read_card(j, u->app.card, &u->card);
		read_notes(j, u->notes, sizeof(u->notes));
		ok = u->number > 0;
		if (!ok)
			snprintf(err, errn, "update.json has no release");
	}
	free(j);
	return ok;
}

/* where update_install's download goes, as it comes */
struct install {
	psa_hash_operation_t hash;
	Handle cia; /* AM's, for a CIA */
	FILE *f; /* the .part file, for a .3dsx */
	unsigned char *buf;
	size_t fill;
	u64 written;
	long long total;
	update_progress progress;
	Result failed; /* AM's or the card's error, or 0 */
};

static int flush(struct install *in)
{
	u32 w = 0;

	if (!in->fill)
		return 1;
	if (in->f) {
		if (fwrite(in->buf, 1, in->fill, in->f) != in->fill)
			in->failed = -1;
	} else {
		Result r = FSFILE_Write(in->cia, &w, in->written, in->buf,
					(u32)in->fill, 0);

		if (R_FAILED(r) || w != in->fill)
			in->failed = R_FAILED(r) ? r : -1;
	}
	if (in->failed)
		return 0;
	in->written += in->fill;
	in->fill = 0;
	if (in->progress)
		in->progress((long long)in->written, in->total);
	return 1;
}

static int install_sink(void *ctx, const void *p, size_t n)
{
	struct install *in = ctx;
	const unsigned char *b = p;

	if (psa_hash_update(&in->hash, b, n) != PSA_SUCCESS)
		return 0;
	while (n) {
		size_t k = CHUNK - in->fill;

		if (k > n)
			k = n;
		memcpy(in->buf + in->fill, b, k);
		in->fill += k;
		b += k;
		n -= k;
		if (in->fill == CHUNK && !flush(in))
			return 0;
	}
	return 1;
}

/* whether the hash finished is the hex digest want */
static int hash_is(psa_hash_operation_t *h, const char *want)
{
	unsigned char d[32];
	char hex[65];
	size_t n;

	if (psa_hash_finish(h, d, sizeof(d), &n) != PSA_SUCCESS || n != 32)
		return 0;
	for (size_t i = 0; i < 32; ++i)
		snprintf(hex + 2 * i, 3, "%02x", d[i]);
	return !strcmp(hex, want);
}

/* the .part file over path, the old file kept until it is in place */
static int put_over(const char *part, const char *path, char *err,
		    size_t errn)
{
	char old[300];

	snprintf(old, sizeof(old), "%s.old", path);
	remove(old);
	if (rename(path, old)) {
		FILE *f = fopen(path, "rb");

		if (f) {
			fclose(f);
			snprintf(err, errn, "%s could not be replaced", path);
			return 0;
		}
	}
	if (rename(part, path)) {
		rename(old, path);
		snprintf(err, errn, "%s could not be replaced", path);
		return 0;
	}
	remove(old);
	return 1;
}

int update_install(const struct update_app *a, const char *path,
		   update_progress progress, char *err, size_t errn)
{
	struct install in = { .total = a->size, .progress = progress };
	struct https h = { 0 };
	char part[300];
	long long got;
	int ok = 0;

	in.hash = psa_hash_operation_init();
	in.buf = malloc(CHUNK);
	if (!in.buf || psa_crypto_init() != PSA_SUCCESS ||
	    psa_hash_setup(&in.hash, PSA_ALG_SHA_256) != PSA_SUCCESS) {
		snprintf(err, errn, "out of memory");
		free(in.buf);
		return 0;
	}
	if (path) {
		snprintf(part, sizeof(part), "%s.part", path);
		in.f = fopen(part, "wb");
		if (!in.f) {
			snprintf(err, errn, "%s could not be written", part);
			goto out;
		}
	} else if (R_FAILED(amInit())) {
		snprintf(err, errn, "The system's title service did not start.");
		goto out;
	} else if (R_FAILED(in.failed = AM_StartCiaInstall(MEDIATYPE_SD,
							     &in.cia))) {
		snprintf(err, errn, "The install did not start (%08lx).",
			 (unsigned long)in.failed);
		amExit();
		goto out;
	}
	got = https_get(&h, a->url, 1, 0, install_sink, &in, err, errn);
	https_close(&h);
	if (got >= 0)
		flush(&in);
	if (in.failed)
		snprintf(err, errn, "Writing the update failed (%08lx).",
			 (unsigned long)in.failed);
	else if (got >= 0 && got != a->size)
		snprintf(err, errn, "The download is %lld bytes, not %lld.",
			 got, a->size);
	else if (got >= 0 && !hash_is(&in.hash, a->sha256))
		snprintf(err, errn, "The download is damaged: not installed.");
	else
		ok = got >= 0;
	if (path) {
		fclose(in.f);
		if (ok)
			ok = put_over(part, path, err, errn);
		else
			remove(part);
	} else {
		Result r = ok ? AM_FinishCiaInstall(in.cia) :
				AM_CancelCIAInstall(in.cia);

		if (ok && R_FAILED(r)) {
			snprintf(err, errn, "The system refused the update "
				 "(%08lx).", (unsigned long)r);
			ok = 0;
		}
		amExit();
	}
out:
	psa_hash_abort(&in.hash);
	free(in.buf);
	return ok;
}
