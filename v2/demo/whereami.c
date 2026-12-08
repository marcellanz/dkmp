/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * whereami: say where this process runs and what it looks like from inside.
 *
 *   whereami [--exit N] [--sleep SECONDS]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "dkminfo.h"

int main(int argc, char **argv)
{
	struct dkminfo di;
	char host[65] = "?";
	int i, code = 0, nap = 0;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--exit") && i + 1 < argc)
			code = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--sleep") && i + 1 < argc)
			nap = atoi(argv[++i]);
	}

	dkminfo_read(&di);
	gethostname(host, sizeof(host) - 1);
	if (!strcmp(di.role, "distributed"))
		printf("whereami: running on %s as pid %d, distributed from %s (pid %d there); "
		       "hostname says %s, stdout is %s\n",
		       di.node, (int)getpid(), di.o_node, di.o_pid, host,
		       isatty(1) ? "a terminal" : "not a terminal");
	else
		printf("whereami: running on %s as pid %d, local; hostname says %s, stdout is %s\n",
		       di.node, (int)getpid(), host,
		       isatty(1) ? "a terminal" : "not a terminal");
	fflush(stdout);
	if (nap)
		sleep(nap);
	return code;
}
