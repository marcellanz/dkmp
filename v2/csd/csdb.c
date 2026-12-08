/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * csdb, capability and system information database
 *
 * A hierarchical key/value store that lives in the memory of the csd.
 * Every function takes the one database mutex, so the threads of the csd
 * can use it freely. Values are handed out as copies.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../include/cs.h"
#include "csdb.h"

static struct csdbe *csdb_root;
static pthread_mutex_t csdb_mutex = PTHREAD_MUTEX_INITIALIZER;

static struct csdbe *csdb_create_entry(const char *name, size_t len)
{
	struct csdbe *e = calloc(1, sizeof(*e));

	if (!e)
		return NULL;
	e->name = strndup(name, len);
	if (!e->name) {
		free(e);
		return NULL;
	}
	e->is_leaf = 1;
	e->mtime = time(NULL);
	return e;
}

static struct csdbe *csdb_find_child(struct csdbe *parent, const char *name, size_t len)
{
	struct csdbe *e;

	for (e = parent->childs; e; e = e->next)
		if (strlen(e->name) == len && !memcmp(e->name, name, len))
			return e;
	return NULL;
}

static void csdb_append_child(struct csdbe *parent, struct csdbe *child)
{
	child->parent = parent;
	child->next = parent->childs;
	if (parent->childs)
		parent->childs->prev = child;
	parent->childs = child;
	parent->is_leaf = 0;
}

/*
 * A key is valid if it starts with the root dot and has no empty parts.
 * "." alone is the root.
 */
int csdb_is_valid_key(const char *key)
{
	const char *c;

	if (!key || key[0] != '.')
		return 0;
	if (key[1] == '\0')
		return 1;
	for (c = key + 1; *c; c++)
		if (*c == '.' && (c[1] == '.' || c[1] == '\0' || c == key + 1))
			return 0;
	return 1;
}

/* walk down to the entry for a key; with create, make the missing parts */
static struct csdbe *csdb_walk(const char *key, int create)
{
	struct csdbe *e = csdb_root, *child;
	const char *part, *end;

	if (!csdb_is_valid_key(key))
		return NULL;
	part = key + 1;
	while (*part) {
		end = strchr(part, '.');
		if (!end)
			end = part + strlen(part);
		child = csdb_find_child(e, part, end - part);
		if (!child) {
			if (!create)
				return NULL;
			child = csdb_create_entry(part, end - part);
			if (!child)
				return NULL;
			csdb_append_child(e, child);
		}
		e = child;
		part = *end ? end + 1 : end;
	}
	return e;
}

static void csdb_free_tree(struct csdbe *e)
{
	struct csdbe *c, *n;

	for (c = e->childs; c; c = n) {
		n = c->next;
		csdb_free_tree(c);
	}
	free(e->name);
	free(e->value);
	free(e);
}

int csdb_init(void)
{
	pthread_mutex_lock(&csdb_mutex);
	if (!csdb_root)
		csdb_root = csdb_create_entry("", 0);
	pthread_mutex_unlock(&csdb_mutex);
	return csdb_root ? 0 : -1;
}

int csdb_key_exist(const char *key)
{
	int found;

	pthread_mutex_lock(&csdb_mutex);
	found = csdb_walk(key, 0) != NULL;
	pthread_mutex_unlock(&csdb_mutex);
	return found;
}

/* assign a value to a key; an old value is replaced */
int csdb_set_value_for_key(const char *key, const char *value)
{
	struct csdbe *e;
	char *copy = strdup(value ? value : "");
	int ret = -ECS_INVALIDKEY;

	if (!copy)
		return -1;
	pthread_mutex_lock(&csdb_mutex);
	e = csdb_walk(key, 1);
	if (e && e != csdb_root) {
		free(e->value);
		e->value = copy;
		e->mtime = time(NULL);
		copy = NULL;
		ret = 0;
	}
	pthread_mutex_unlock(&csdb_mutex);
	free(copy);
	return ret;
}

/* get a copy of the value of a key; the caller frees it */
int csdb_get_value_for_key(const char *key, char **val)
{
	struct csdbe *e;
	int ret;

	*val = NULL;
	pthread_mutex_lock(&csdb_mutex);
	e = csdb_walk(key, 0);
	if (!e) {
		ret = -ECS_NOENTRY;
	} else if (!e->value) {
		ret = -ECS_NOVALUE;
	} else {
		*val = strdup(e->value);
		ret = *val ? 0 : -1;
	}
	pthread_mutex_unlock(&csdb_mutex);
	return ret;
}

/* append to the value of a key, with btwn between the old and the new part */
int csdb_append_value_for_key(const char *key, const char *value, const char *btwn)
{
	struct csdbe *e;
	char *joined;
	int ret = -ECS_INVALIDKEY;

	pthread_mutex_lock(&csdb_mutex);
	e = csdb_walk(key, 1);
	if (e && e != csdb_root) {
		if (!e->value || !e->value[0]) {
			joined = strdup(value);
		} else {
			joined = malloc(strlen(e->value) + strlen(btwn) + strlen(value) + 1);
			if (joined)
				sprintf(joined, "%s%s%s", e->value, btwn, value);
		}
		if (joined) {
			free(e->value);
			e->value = joined;
			e->mtime = time(NULL);
			ret = 0;
		} else {
			ret = -1;
		}
	}
	pthread_mutex_unlock(&csdb_mutex);
	return ret;
}

/* remove a key and everything below it */
int csdb_remove_from_key(const char *key)
{
	struct csdbe *e;
	int ret = -ECS_NOENTRY;

	pthread_mutex_lock(&csdb_mutex);
	e = csdb_walk(key, 0);
	if (e && e != csdb_root) {
		if (e->prev)
			e->prev->next = e->next;
		else
			e->parent->childs = e->next;
		if (e->next)
			e->next->prev = e->prev;
		if (!e->parent->childs)
			e->parent->is_leaf = 1;
		csdb_free_tree(e);
		ret = 0;
	}
	pthread_mutex_unlock(&csdb_mutex);
	return ret;
}

/*
 * The names of the entries one level below a key, as a NULL terminated
 * list and/or as one blank separated string. Returns their number.
 */
int csdb_get_child_names_for_key(const char *key, char ***child_names,
				 char **child_names_as_string)
{
	struct csdbe *e, *c;
	char **names = NULL, *str = NULL;
	size_t len = 0;
	int n = 0, i = 0;

	if (child_names)
		*child_names = NULL;
	if (child_names_as_string)
		*child_names_as_string = NULL;

	pthread_mutex_lock(&csdb_mutex);
	e = csdb_walk(key, 0);
	if (!e) {
		pthread_mutex_unlock(&csdb_mutex);
		return -ECS_NOENTRY;
	}
	for (c = e->childs; c; c = c->next) {
		n++;
		len += strlen(c->name) + 1;
	}
	if (n && child_names)
		names = calloc(n + 1, sizeof(char *));
	if (n && child_names_as_string)
		str = calloc(1, len + 1);
	for (c = e->childs; c; c = c->next, i++) {
		if (names)
			names[i] = strdup(c->name);
		if (str) {
			if (i)
				strcat(str, " ");
			strcat(str, c->name);
		}
	}
	pthread_mutex_unlock(&csdb_mutex);

	if (child_names)
		*child_names = names;
	if (child_names_as_string)
		*child_names_as_string = str;
	return n;
}

static void csdb_dump_entry(struct csdbe *e, char *path, size_t len, int fd)
{
	struct csdbe *c;
	size_t n = strlen(e->name);

	if (e != csdb_root) {
		if (len + n + 2 > KSIZE)
			return;
		path[len++] = '.';
		memcpy(path + len, e->name, n);
		len += n;
		path[len] = '\0';
		if (e->value)
			dprintf(fd, "%s=%s\n", path, e->value);
	}
	for (c = e->childs; c; c = c->next)
		csdb_dump_entry(c, path, len, fd);
}

/* write "key=value" lines for a key and everything below it */
int csdb_dump_from_key(const char *key, int fd)
{
	char path[KSIZE] = "";
	struct csdbe *e, *p;
	char *parts[64];
	int n = 0;

	pthread_mutex_lock(&csdb_mutex);
	e = csdb_walk(key, 0);
	if (!e) {
		pthread_mutex_unlock(&csdb_mutex);
		return -ECS_NOENTRY;
	}
	/* the path of the parents of the start entry */
	for (p = e->parent; p && p != csdb_root && n < 64; p = p->parent)
		parts[n++] = p->name;
	while (n-- > 0) {
		strncat(path, ".", sizeof(path) - strlen(path) - 1);
		strncat(path, parts[n], sizeof(path) - strlen(path) - 1);
	}
	csdb_dump_entry(e, path, strlen(path), fd);
	pthread_mutex_unlock(&csdb_mutex);
	return 0;
}

time_t csdb_get_mtime_for_key(const char *key)
{
	struct csdbe *e;
	time_t t = 0;

	pthread_mutex_lock(&csdb_mutex);
	e = csdb_walk(key, 0);
	if (e)
		t = e->mtime;
	pthread_mutex_unlock(&csdb_mutex);
	return t;
}

/* libMesaGL.so.3 -> libMesaGL_so_3: a key part must not contain dots */
void csdb_escape(char *part)
{
	for (; *part; part++)
		if (*part == '.')
			*part = '_';
}
