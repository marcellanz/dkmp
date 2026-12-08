/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * dkminfo.h: where does this process really run?
 *
 * A distributed process sees the host name of the node it was started on.
 * /proc/self/dkm is opened on the node it runs on and tells the truth.
 */
#ifndef DKMINFO_H
#define DKMINFO_H

#include <stdio.h>
#include <string.h>

struct dkminfo {
	char role[65];
	char node[65];		/* node this process runs on */
	char o_node[65];	/* node it was started on */
	int o_pid;
	int r_pid;
};

static inline void dkminfo_read(struct dkminfo *di)
{
	char line[256], key[32], val[65];
	FILE *f = fopen("/proc/self/dkm", "r");

	memset(di, 0, sizeof(*di));
	strcpy(di->role, "local");
	strcpy(di->node, "?");
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "%31[^:]: %64s", key, val) != 2)
			continue;
		if (!strcmp(key, "role"))
			snprintf(di->role, sizeof(di->role), "%s", val);
		else if (!strcmp(key, "node"))
			snprintf(di->node, sizeof(di->node), "%s", val);
		else if (!strcmp(key, "o_node"))
			snprintf(di->o_node, sizeof(di->o_node), "%s", val);
		else if (!strcmp(key, "o_pid"))
			sscanf(val, "%d", &di->o_pid);
		else if (!strcmp(key, "r_pid"))
			sscanf(val, "%d", &di->r_pid);
	}
	fclose(f);
}

#endif
