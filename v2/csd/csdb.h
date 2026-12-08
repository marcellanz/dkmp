/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _CSDB_H
#define _CSDB_H
/*
 * csdb.h, capability and system information database header file
 */

#include <time.h>

struct csdbe {
	char *name;		/* the entry's name */
	char *value;		/* the entry's value */
	struct csdbe *childs;	/* its children */
	struct csdbe *parent;	/* its parent */
	struct csdbe *next;	/* the next entry on the same level */
	struct csdbe *prev;	/* the previous entry on the same level */
	time_t mtime;		/* time of last modification */
	unsigned is_leaf;	/* it is a leaf or not */
};

/* Data structure of csdb
 *
 *     _____
 *    |     | csdb_root
 *    |     |
 *    |_____|
 *    /
 *   / childs
 *  /______            _____
 *  |      |---next-->|     |---next-->
 *  |      |          |     |
 *  |______|<--prev---|_____|<--prev---
 *                    /
 *                   / childs
 *                  /______           _____
 *                 |      |---next-->|     |---next-->
 *                 |      |          |     |
 *                 |______|<--prev---|_____|<--prev---
 *
 * A key names a path from the root: ".node.defiant.mem.free". The leading
 * dot is the root, the following dots separate the key parts. A key part
 * that contains dots itself (a library or file name) is stored with the
 * dots replaced by '_', see csdb_escape().
 */

int csdb_init(void);
int csdb_is_valid_key(const char *key);
int csdb_key_exist(const char *key);
int csdb_set_value_for_key(const char *key, const char *value);
int csdb_get_value_for_key(const char *key, char **val);
int csdb_append_value_for_key(const char *key, const char *value, const char *btwn);
int csdb_remove_from_key(const char *key);
int csdb_get_child_names_for_key(const char *key, char ***child_names,
				 char **child_names_as_string);
int csdb_dump_from_key(const char *key, int fd);
time_t csdb_get_mtime_for_key(const char *key);
void csdb_escape(char *part);

#endif
