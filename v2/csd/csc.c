/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * csc, capability and system information collector
 *
 * Everything that gathers data for the database: the state of the local
 * node from /proc, the libraries it offers, the requirements of the
 * registered applications, and the values other nodes are asked for.
 */
#include <dirent.h>
#include <elf.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../include/cs.h"
#include "csc.h"
#include "csd.h"
#include "csl.h"

const char *cs_hostname(void)
{
	static char name[NODE_SIZE];

	if (!name[0] && gethostname(name, sizeof(name) - 1))
		strcpy(name, "localhost");
	return name;
}

/* ".app.<path>[.<sub>]"; dots in the path are escaped */
void csc_app_key(char *key, size_t size, const char *app, const char *sub)
{
	char part[APP_SIZE];

	snprintf(part, sizeof(part), "%s", app);
	csdb_escape(part);
	if (sub)
		snprintf(key, size, ".app.%s.%s", part, sub);
	else
		snprintf(key, size, ".app.%s", part);
}

int csc_node_is_alive(const char *node_name)
{
	char key[KSIZE];

	snprintf(key, sizeof(key), ".alive.%s", node_name);
	return csdb_key_exist(key);
}

int csc_node_not_alive(const char *node_name)
{
	char key[KSIZE];

	if (!node_name)
		return -1;
	snprintf(key, sizeof(key), ".alive.%s", node_name);
	csdb_remove_from_key(key);
	return 0;
}

static void cs_free_names(char **names)
{
	char **n;

	if (!names)
		return;
	for (n = names; *n; n++)
		free(*n);
	free(names);
}

/*
 * Forget nodes that have stopped sending hello packets. In 1999 a node was
 * only dropped when a request to it timed out.
 */
void csc_expire_alive_nodes(void)
{
	char **nodes, **n, key[KSIZE];
	time_t now = time(NULL);

	if (csdb_get_child_names_for_key(".alive", &nodes, NULL) < 1)
		return;
	for (n = nodes; *n; n++) {
		snprintf(key, sizeof(key), ".alive.%s.loadavg1", *n);
		if (now - csdb_get_mtime_for_key(key) > CSD_ALIVE_TIMEOUT) {
			cs_log_err(CS_LOG, "node %s is silent, removed from alive nodes\n", *n);
			csc_node_not_alive(*n);
		}
	}
	cs_free_names(nodes);
}

/*
 * Do all default requests given by the def_req.rc file for all alive nodes.
 */
int csc_do_def_req_for_alive_nodes(void)
{
	char **alive_nodes, **node;
	char *req_str, *requests, *req, *save;
	char key[KSIZE];

	if (csdb_get_child_names_for_key(".alive", &alive_nodes, NULL) < 1)
		return -1;
	if (csdb_get_value_for_key(".config.def_db_req", &req_str) < 0) {
		cs_free_names(alive_nodes);
		return -1;
	}

	for (node = alive_nodes; *node; node++) {
		if (!strcmp(cs_hostname(), *node))
			continue;
		requests = strdup(req_str);
		for (req = strtok_r(requests, " ", &save); req;
		     req = strtok_r(NULL, " ", &save)) {
			snprintf(key, sizeof(key), ".node.%s%s", *node, req);
			if (cs_do_db_request_for_node(*node, key) < 0)
				break;	/* the node does not answer; try again next cycle */
		}
		free(requests);
	}
	free(req_str);
	cs_free_names(alive_nodes);
	return 0;
}

static char *cs_read_file(const char *path, size_t *len)
{
	char *buf = NULL;
	size_t size = 0, used = 0;
	ssize_t n;
	int fd = open(path, O_RDONLY);

	if (fd < 0)
		return NULL;
	for (;;) {
		if (used + 4096 + 1 > size) {
			size = size ? size * 2 : 8192;
			buf = realloc(buf, size);
			if (!buf)
				break;
		}
		n = read(fd, buf + used, 4096);
		if (n <= 0)
			break;
		used += n;
	}
	close(fd);
	if (buf)
		buf[used] = '\0';
	if (len)
		*len = used;
	return buf;
}

/*
 * Read the default requests for alive nodes and store them in the local
 * database under .config.def_db_req.
 */
int csc_read_default_db_requests_from_file(const char *path)
{
	const char key[] = ".config.def_db_req";
	char *text = cs_read_file(path, NULL), *line, *save;

	if (!text) {
		cs_log_err(CS_LOG, "could not open %s\n", path);
		return -1;
	}
	csdb_remove_from_key(key);
	for (line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		if (line[0] != '.')
			continue;
		csdb_append_value_for_key(key, line, " ");
	}
	free(text);
	return 0;
}

/*
 * Read the registered applications from a file and store them in the local
 * database under .app.<path>, together with the libraries they need
 * (.app.<path>.lib).
 */
int csc_read_registered_apps_from_file(const char *path)
{
	char *text = cs_read_file(path, NULL), *line, *save;
	char key[KSIZE];

	if (!text) {
		cs_log_err(CS_LOG, "could not open %s\n", path);
		return -1;
	}
	for (line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		if (line[0] != '/')
			continue;
		csc_app_key(key, sizeof(key), line, "name");
		csdb_set_value_for_key(key, line);
		csc_scan_libs_for_app(line);
	}
	free(text);
	return 0;
}

int csc_dump_db_to_file(const char *path, const char *key)
{
	int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);

	if (fd < 0)
		return -1;
	csdb_dump_from_key(key, fd);
	close(fd);
	return 0;
}

/* read a dump written by csc_dump_db_to_file() back into the database */
int csc_read_db_from_file(const char *path)
{
	char *text = cs_read_file(path, NULL), *line, *save, *value;

	if (!text)
		return -1;
	for (line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		value = strchr(line, '=');
		if (!value)
			continue;
		*value++ = '\0';
		csdb_set_value_for_key(line, value);
	}
	free(text);
	return 0;
}

/*
 * Check if this node is able to execute an application. The requirements
 * are blank separated: a word starting with '/' is a file that has to be
 * executable here, any other word is a library that has to be known.
 */
int csc_cap_to_exec(const char *requirements)
{
	char *req = strdup(requirements), *tok, *save;
	char key[KSIZE], name[VSIZE];
	int ok = 1;

	if (!req)
		return -1;
	for (tok = strtok_r(req, " \n", &save); tok && ok; tok = strtok_r(NULL, " \n", &save)) {
		if (tok[0] == '/') {
			ok = access(tok, X_OK) == 0;
		} else {
			snprintf(name, sizeof(name), "%s", tok);
			csdb_escape(name);
			snprintf(key, sizeof(key), ".lib.%s", name);
			ok = csdb_key_exist(key);
		}
	}
	free(req);
	return ok;
}

int csc_get_libs_for_app(const char *appname, char **libs)
{
	char key[KSIZE];

	csc_app_key(key, sizeof(key), appname, "lib");
	return csdb_get_value_for_key(key, libs);
}

/*
 * The shared libraries of an ELF file: its interpreter (PT_INTERP) and its
 * DT_NEEDED entries. In 1999 this was the output of "ld-linux.so.2 --list".
 */
#define CS_SCAN_ELF(BITS)							\
static void cs_scan_elf##BITS(const unsigned char *map, size_t size,		\
			      const char *key)					\
{										\
	const Elf##BITS##_Ehdr *eh = (const void *)map;				\
	const Elf##BITS##_Phdr *ph, *dynph = NULL;				\
	const Elf##BITS##_Dyn *dyn;						\
	const char *strtab = NULL, *base;					\
	size_t i, n, strsz = 0, off;						\
										\
	if (eh->e_phoff > size ||						\
	    eh->e_phnum * sizeof(*ph) > size - eh->e_phoff)			\
		return;								\
	ph = (const void *)(map + eh->e_phoff);					\
	for (i = 0; i < eh->e_phnum; i++) {					\
		if (ph[i].p_offset > size || ph[i].p_filesz > size - ph[i].p_offset) \
			continue;						\
		if (ph[i].p_type == PT_INTERP && ph[i].p_filesz > 1) {		\
			char interp[VSIZE];					\
			snprintf(interp, sizeof(interp), "%.*s",		\
				 (int)ph[i].p_filesz, map + ph[i].p_offset);	\
			base = strrchr(interp, '/');				\
			csdb_append_value_for_key(key, base ? base + 1 : interp, " "); \
		} else if (ph[i].p_type == PT_DYNAMIC) {			\
			dynph = &ph[i];						\
		}								\
	}									\
	if (!dynph)								\
		return;								\
	dyn = (const void *)(map + dynph->p_offset);				\
	n = dynph->p_filesz / sizeof(*dyn);					\
	for (i = 0; i < n && dyn[i].d_tag != DT_NULL; i++) {			\
		size_t j;							\
		if (dyn[i].d_tag == DT_STRSZ)					\
			strsz = dyn[i].d_un.d_val;				\
		if (dyn[i].d_tag != DT_STRTAB)					\
			continue;						\
		for (j = 0; j < eh->e_phnum; j++) {	/* address -> offset */	\
			if (ph[j].p_type != PT_LOAD ||				\
			    dyn[i].d_un.d_ptr < ph[j].p_vaddr ||		\
			    dyn[i].d_un.d_ptr >= ph[j].p_vaddr + ph[j].p_filesz) \
				continue;					\
			off = dyn[i].d_un.d_ptr - ph[j].p_vaddr + ph[j].p_offset; \
			if (off < size)						\
				strtab = (const char *)map + off;		\
		}								\
	}									\
	if (!strtab)								\
		return;								\
	if (strsz > size - (size_t)(strtab - (const char *)map))		\
		strsz = size - (size_t)(strtab - (const char *)map);		\
	for (i = 0; i < n && dyn[i].d_tag != DT_NULL; i++) {			\
		if (dyn[i].d_tag != DT_NEEDED || dyn[i].d_un.d_val >= strsz)	\
			continue;						\
		if (memchr(strtab + dyn[i].d_un.d_val, 0, strsz - dyn[i].d_un.d_val)) \
			csdb_append_value_for_key(key, strtab + dyn[i].d_un.d_val, " "); \
	}									\
}

CS_SCAN_ELF(32)
CS_SCAN_ELF(64)

/*
 * Register an application: determine the libraries it requires and store
 * them under .app.<path>.lib. A static binary or a script has none.
 */
int csc_scan_libs_for_app(const char *appname)
{
	char key[KSIZE];
	unsigned char *map;
	struct stat st;
	int fd;

	csc_app_key(key, sizeof(key), appname, "lib");
	csdb_set_value_for_key(key, "");

	fd = open(appname, O_RDONLY);
	if (fd < 0)
		return -1;
	if (fstat(fd, &st) || st.st_size < (off_t)sizeof(Elf32_Ehdr)) {
		close(fd);
		return 0;
	}
	map = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED)
		return -1;
	if (!memcmp(map, ELFMAG, SELFMAG) && map[EI_DATA] == ELFDATA2LSB) {
		if (map[EI_CLASS] == ELFCLASS32)
			cs_scan_elf32(map, st.st_size, key);
		else if (map[EI_CLASS] == ELFCLASS64 &&
			 st.st_size >= (off_t)sizeof(Elf64_Ehdr))
			cs_scan_elf64(map, st.st_size, key);
	}
	munmap(map, st.st_size);
	return 0;
}

/*
 * Scan the local node for the shared libraries it offers and store them
 * under .lib.<name>. In 1999 this was the output of "ldconfig -p".
 */
int csc_scan_libs(void)
{
	static const char *const dirs[] = {
		"/lib", "/usr/lib", "/lib64", "/usr/lib64", "/usr/local/lib", NULL
	};
	char key[KSIZE], name[VSIZE];
	struct dirent *de;
	DIR *dir;
	int i;

	for (i = 0; dirs[i]; i++) {
		dir = opendir(dirs[i]);
		if (!dir)
			continue;
		while ((de = readdir(dir))) {
			if (!strstr(de->d_name, ".so"))
				continue;
			snprintf(name, sizeof(name), "%s", de->d_name);
			csdb_escape(name);
			snprintf(key, sizeof(key), ".lib.%s", name);
			csdb_set_value_for_key(key, "(ELF)");
		}
		closedir(dir);
	}
	return 0;
}

/*
 * Search all nodes that are able to execute the registered applications.
 */
int csc_update_cap_nodes_for_apps(void)
{
	char **apps, **app, key[KSIZE], *name;

	if (csdb_get_child_names_for_key(".app", &apps, NULL) < 1)
		return -1;
	for (app = apps; *app; app++) {
		snprintf(key, sizeof(key), ".app.%s.name", *app);
		if (csdb_get_value_for_key(key, &name) < 0)
			continue;
		csc_update_cap_nodes_for_app(name);
		free(name);
	}
	cs_free_names(apps);
	return 0;
}

int csc_update_cap_nodes_for_app(const char *app)
{
	char **alive_nodes, **node;
	char *libs = NULL, *req, *capnodes;
	char key[KSIZE];
	size_t len = 1;
	int ok;

	if (csc_get_libs_for_app(app, &libs) < 0)
		return -1;
	req = malloc(strlen(app) + strlen(libs) + 2);
	sprintf(req, "%s %s", app, libs);
	free(libs);

	if (csdb_get_child_names_for_key(".alive", &alive_nodes, NULL) < 1) {
		free(req);
		return -1;
	}
	for (node = alive_nodes; *node; node++)
		len += strlen(*node) + 1;
	capnodes = calloc(1, len);

	for (node = alive_nodes; *node; node++) {
		if (!strcmp(*node, cs_hostname()))
			ok = csc_cap_to_exec(req);
		else
			ok = cs_do_cap_request_for_node(*node, req);
		if (ok > 0) {
			if (capnodes[0])
				strcat(capnodes, " ");
			strcat(capnodes, *node);
		}
	}
	csc_app_key(key, sizeof(key), app, "capnodes");
	csdb_set_value_for_key(key, capnodes);

	free(capnodes);
	free(req);
	cs_free_names(alive_nodes);
	return 0;
}

static void cs_set_node_value(const char *sub, const char *value)
{
	char key[KSIZE];

	snprintf(key, sizeof(key), ".node.%s.%s", cs_hostname(), sub);
	csdb_set_value_for_key(key, value);
}

/*
 * .node.<name>.load.avg1    load in the last minute
 * .node.<name>.load.avg5    load in the last 5 minutes
 * .node.<name>.load.avg15   load in the last 15 minutes
 * .node.<name>.load.active  number of running processes (without the csd)
 * .node.<name>.load.nop     number of all processes
 * .node.<name>.load.lastpid the last pid
 */
int csc_set_load(void)
{
	/* /proc/loadavg: 3.81 2.96 1.65 2/91 28094 */
	static pthread_mutex_t load_mutex = PTHREAD_MUTEX_INITIALIZER;
	char avg1[20], avg5[20], avg15[20], active[20], lastpid[20];
	int run, nop, i, min_run = -1, ok = 0;
	char *text;

	/*
	 * The number of running processes is a snapshot. A process that
	 * computes is in every snapshot, one that just happens to be awake
	 * is not: take the smallest of three. The mutex keeps a second
	 * thread of the csd from being one of the runnable processes.
	 */
	pthread_mutex_lock(&load_mutex);
	for (i = 0; i < 3; i++) {
		if (i)
			usleep(15000);
		text = cs_read_file("/proc/loadavg", NULL);
		if (!text)
			break;
		ok = sscanf(text, "%19s %19s %19s %d/%d %19s", avg1, avg5, avg15, &run,
			    &nop, lastpid) == 6;
		free(text);
		if (!ok)
			break;
		/* the thread reading the file counts itself as running */
		if (min_run < 0 || run - 1 < min_run)
			min_run = run > 0 ? run - 1 : 0;
	}
	if (ok) {
		cs_set_node_value("load.avg1", avg1);
		cs_set_node_value("load.avg5", avg5);
		cs_set_node_value("load.avg15", avg15);
		snprintf(active, sizeof(active), "%d", min_run);
		cs_set_node_value("load.active", active);
		snprintf(active, sizeof(active), "%d", nop);
		cs_set_node_value("load.nop", active);
		cs_set_node_value("load.lastpid", lastpid);
	}
	pthread_mutex_unlock(&load_mutex);
	return ok ? 0 : -1;
}

/*
 * .node.<name>.uptime.sreboot  seconds since reboot
 * .node.<name>.uptime.idle     seconds in idle since reboot
 */
int csc_set_uptime(void)
{
	char *text = cs_read_file("/proc/uptime", NULL);
	char sreboot[32], idle[32];

	if (!text)
		return -1;
	if (sscanf(text, "%31s %31s", sreboot, idle) == 2) {
		cs_set_node_value("uptime.sreboot", sreboot);
		cs_set_node_value("uptime.idle", idle);
	}
	free(text);
	return 0;
}

static long long cs_meminfo(const char *text, const char *field)
{
	const char *p = strstr(text, field);

	/* "MemTotal:       59636 kB" */
	return p ? atoll(p + strlen(field)) * 1024 : 0;
}

/*
 * .node.<name>.mem.{total,used,free,shared,buffers,cached}
 * .node.<name>.mem.{swaptotal,swapused,swapfree}       all in bytes
 */
int csc_set_mem(void)
{
	char *text = cs_read_file("/proc/meminfo", NULL);
	long long total, free_mem, swaptotal, swapfree;
	char v[32];

	if (!text)
		return -1;
	total = cs_meminfo(text, "MemTotal:");
	free_mem = cs_meminfo(text, "MemFree:");
	swaptotal = cs_meminfo(text, "SwapTotal:");
	swapfree = cs_meminfo(text, "SwapFree:");

#define CS_MEM(sub, val) do { snprintf(v, sizeof(v), "%lld", (long long)(val)); \
			      cs_set_node_value(sub, v); } while (0)
	CS_MEM("mem.total", total);
	CS_MEM("mem.used", total - free_mem);
	CS_MEM("mem.free", free_mem);
	CS_MEM("mem.shared", cs_meminfo(text, "Shmem:"));
	CS_MEM("mem.buffers", cs_meminfo(text, "Buffers:"));
	CS_MEM("mem.cached", cs_meminfo(text, "\nCached:"));
	CS_MEM("mem.swaptotal", swaptotal);
	CS_MEM("mem.swapused", swaptotal - swapfree);
	CS_MEM("mem.swapfree", swapfree);
#undef CS_MEM
	free(text);
	return 0;
}

/*
 * .node.<name>.cpu.nrcpu                    number of cpus
 * .node.<name>.cpu.all.{user,nice,sys,idle} jiffies of all cpus
 * .node.<name>.cpu.<n>.{user,nice,sys,idle} the same for cpu n
 */
int csc_set_cpu(void)
{
	/* /proc/stat: cpu  26923 0 42114 1047365 ...
	 *             cpu0 13564 0 22142 522495 ...   */
	char *text = cs_read_file("/proc/stat", NULL), *line, *save;
	char name[20], user[24], nice[24], sys[24], idle[24], sub[64], v[16];
	int nr_cpu = 0;

	if (!text)
		return -1;
	for (line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		const char *which;

		if (strncmp(line, "cpu", 3) ||
		    sscanf(line, "%19s %23s %23s %23s %23s", name, user, nice, sys, idle) != 5)
			continue;
		if (name[3] == '\0') {
			which = "all";
		} else {
			which = name + 3;
			nr_cpu++;
		}
		snprintf(sub, sizeof(sub), "cpu.%s.user", which);
		cs_set_node_value(sub, user);
		snprintf(sub, sizeof(sub), "cpu.%s.nice", which);
		cs_set_node_value(sub, nice);
		snprintf(sub, sizeof(sub), "cpu.%s.sys", which);
		cs_set_node_value(sub, sys);
		snprintf(sub, sizeof(sub), "cpu.%s.idle", which);
		cs_set_node_value(sub, idle);
	}
	snprintf(v, sizeof(v), "%d", nr_cpu ? nr_cpu : 1);
	cs_set_node_value("cpu.nrcpu", v);
	free(text);
	return 0;
}

void csc_set_dynamic_values(void)
{
	csc_set_load();
	csc_set_uptime();
	csc_set_mem();
	csc_set_cpu();
}
