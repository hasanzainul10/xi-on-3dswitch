/* The update channel of update.h */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psa/crypto.h>

#include "https.h"
#include "json.h"
#include "update.h"
#include "update_key.h"

#define REPO "https://github.com/hasanzainul10/xi-on-3dswitch"
#define JSON_MOST 32768
#define FORMAT 1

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
	char cards[4096], o[1536];

	if (!object(j, "cards", cards, sizeof(cards)) ||
	    !object(cards, folder, o, sizeof(o)))
		return 0;
	json_str(o, "zip", c->zip, sizeof(c->zip));
	c->zip_size = num(o, "zip_size");
	json_str(o, "list", c->list, sizeof(c->list));
	c->list_size = num(o, "list_size");
	json_str(o, "list_sha256", c->list_sha256, sizeof(c->list_sha256));
	c->files = num(o, "files");
	c->bytes = num(o, "bytes");
	json_str(o, "save", c->save, sizeof(c->save));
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
