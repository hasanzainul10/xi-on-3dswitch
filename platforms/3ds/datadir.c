/*
 * The data set's list of files, sorted for a binary search: data_path
 * runs for every sound and effect, too often to ask the card each time.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "datadir.h"

struct list {
	char *text;
	char **files;
	int n;
};

static char g_name[32];
static struct list g_list;

static int by_name(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static void list_free(struct list *l)
{
	free(l->files);
	free(l->text);
	memset(l, 0, sizeof(*l));
}

/* files.txt's lines, each a path below the set's folder */
static int read_list(const char *name, struct list *l)
{
	char path[DATA_PATH];
	FILE *f;
	long size;
	int lines = 0;

	memset(l, 0, sizeof(*l));
	snprintf(path, sizeof(path), DATA_DIR "/sets/%s/files.txt", name);
	f = fopen(path, "rb");
	if (!f)
		return 0;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	if (size < 0 || fseek(f, 0, SEEK_SET)) {
		fclose(f);
		return 0;
	}
	l->text = malloc(size + 1);
	if (!l->text || fread(l->text, 1, size, f) != (size_t)size) {
		fclose(f);
		list_free(l);
		return 0;
	}
	fclose(f);
	l->text[size] = 0;
	for (long i = 0; i < size; ++i)
		lines += l->text[i] == '\n';
	l->files = malloc(sizeof(*l->files) * (lines + 1));
	if (!l->files) {
		list_free(l);
		return 0;
	}
	for (char *line = strtok(l->text, "\r\n"); line;
	     line = strtok(NULL, "\r\n"))
		l->files[l->n++] = line;
	qsort(l->files, l->n, sizeof(*l->files), by_name);
	return 1;
}

int data_set(const char *name)
{
	struct list l = { 0 };

	if (name && name[0] && !read_list(name, &l))
		return 0;
	list_free(&g_list);
	g_list = l;
	snprintf(g_name, sizeof(g_name), "%s", name ? name : "");
	return 1;
}

const char *data_set_name(void)
{
	return g_name;
}

int data_set_files(void)
{
	return g_list.n;
}

static void vdata_path(char *out, size_t n, const char *fmt, va_list ap)
{
	char rel[DATA_PATH];
	const char *key = rel;

	vsnprintf(rel, sizeof(rel), fmt, ap);
	if (g_list.n && bsearch(&key, g_list.files, g_list.n,
				sizeof(*g_list.files), by_name))
		snprintf(out, n, DATA_DIR "/sets/%s/%s", g_name, rel);
	else
		snprintf(out, n, DATA_DIR "/%s", rel);
}

char *data_path(char *out, size_t n, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vdata_path(out, n, fmt, ap);
	va_end(ap);
	return out;
}

int data_format(void)
{
	FILE *f = fopen(DATA_FILE("data.version"), "r");
	int n = 1;

	if (f) {
		if (fscanf(f, "%d", &n) != 1)
			n = 0;
		fclose(f);
	}
	return n;
}

struct data_file data_file(const char *fmt, ...)
{
	struct data_file f;
	va_list ap;

	va_start(ap, fmt);
	vdata_path(f.path, sizeof(f.path), fmt, ap);
	va_end(ap);
	return f;
}
