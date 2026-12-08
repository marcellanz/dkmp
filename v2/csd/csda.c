/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * csda, capability and system information distribution arbiter
 *
 * Decides on which node an application is executed. ikcd asks through a
 * message queue while a process is inside execve(); the answer is the name
 * of a node.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/stat.h>
#include <time.h>

#include "csc.h"
#include "csda.h"
#include "csdb.h"
#include "csd.h"
#include "csl.h"

/*
 * How much better another node has to be before a process is sent away.
 * An idle node keeps its own work.
 */
#define CSDA_LOCAL_BONUS	0.05

/*
 * Placements that are too fresh to show up in anybody's load figures.
 * Without them, three jobs started in a row all go to the node that
 * looked best when the first one was started.
 */
#define CSDA_MAX_RECENT		64
#define CSDA_RECENT_SECONDS	((int)(3 * CSD_HELLORATE / 1000000))

static struct {
	char node[NODE_SIZE];
	time_t when;
} csda_recent[CSDA_MAX_RECENT];
static pthread_mutex_t csda_recent_mutex = PTHREAD_MUTEX_INITIALIZER;

static void csda_note_placement(const char *node)
{
	static int next;

	pthread_mutex_lock(&csda_recent_mutex);
	snprintf(csda_recent[next].node, NODE_SIZE, "%s", node);
	csda_recent[next].when = time(NULL);
	next = (next + 1) % CSDA_MAX_RECENT;
	pthread_mutex_unlock(&csda_recent_mutex);
}

static int csda_recent_placements(const char *node)
{
	time_t now = time(NULL);
	int i, n = 0;

	pthread_mutex_lock(&csda_recent_mutex);
	for (i = 0; i < CSDA_MAX_RECENT; i++)
		if (csda_recent[i].when && now - csda_recent[i].when <= CSDA_RECENT_SECONDS &&
		    !strcmp(csda_recent[i].node, node))
			n++;
	pthread_mutex_unlock(&csda_recent_mutex);
	return n;
}

static double csda_value(const char *fmt, const char *node, double dflt)
{
	char key[KSIZE], *val;
	double d;

	snprintf(key, sizeof(key), fmt, node);
	if (csdb_get_value_for_key(key, &val) < 0)
		return dflt;
	d = atof(val);
	free(val);
	return d;
}

/*
 * Calculate the goodness of a node.
 *
 * The formula is the one of 1999: the load averages of the last 1, 5 and
 * 15 minutes, weighted 0.7 / 0.2 / 0.1. Two of the refinements the thesis
 * names as future work are added to the one-minute term, because a load
 * average needs most of a minute to notice a new process: the number of
 * processes that are runnable right now, per cpu, and the processes this
 * arbiter itself has just placed on the node.
 */
double csda_calc_bench(const char *node)
{
	double load1, load5, load15, running, nrcpu;

	if (!strcmp(node, cs_hostname())) {
		load1 = csda_value(".node.%s.load.avg1", node, -1);
		load5 = csda_value(".node.%s.load.avg5", node, 0);
		load15 = csda_value(".node.%s.load.avg15", node, 0);
		running = csda_value(".node.%s.load.active", node, 0);
	} else {
		/* the values of the last hello packet are the freshest */
		load1 = csda_value(".alive.%s.loadavg1", node, -1);
		load5 = csda_value(".alive.%s.loadavg5", node, 0);
		load15 = csda_value(".alive.%s.loadavg15", node, 0);
		running = csda_value(".alive.%s.active", node, 0);
	}
	if (load1 < 0)
		return 0;
	nrcpu = csda_value(".node.%s.cpu.nrcpu", node, 1);
	if (nrcpu < 1)
		nrcpu = 1;

	running /= nrcpu;
	if (running > load1)
		load1 = running;
	load1 += csda_recent_placements(node) / nrcpu;

	return (1 / (1 + load1)) * 0.7 + (1 / (1 + load5)) * 0.2 + (1 / (1 + load15)) * 0.1;
}

/*
 * Find the best node for an application among the nodes that are alive and
 * able to execute it. Returns -1 if the application is not registered for
 * distribution; the caller then uses the local node.
 */
int csda_best_node_for_app(const char *app_name, char *node_name)
{
	char key[KSIZE], *cap_nodes, *node, *save, *forced = NULL;
	double bench, max_bench = -1, local_bench = -1;
	const char *self = cs_hostname();

	node_name[0] = '\0';
	csc_app_key(key, sizeof(key), app_name, "capnodes");
	if (csdb_get_value_for_key(key, &cap_nodes) < 0)
		return -1;

	/* .config.force_node pins every registered application to one node */
	csdb_get_value_for_key(".config.force_node", &forced);

	for (node = strtok_r(cap_nodes, " ", &save); node; node = strtok_r(NULL, " ", &save)) {
		if (!csc_node_is_alive(node))
			continue;
		if (forced && forced[0]) {
			if (!strcmp(forced, node)) {
				snprintf(node_name, NODE_SIZE, "%s", node);
				max_bench = 1;
			}
			continue;
		}
		bench = csda_calc_bench(node);
		if (!strcmp(node, self))
			local_bench = bench;
		if (bench > max_bench) {
			max_bench = bench;
			snprintf(node_name, NODE_SIZE, "%s", node);
		}
	}
	free(cap_nodes);
	free(forced);

	if (max_bench < 0)
		return -1;
	if (local_bench >= 0 && local_bench + CSDA_LOCAL_BONUS >= max_bench)
		snprintf(node_name, NODE_SIZE, "%s", self);
	csda_note_placement(node_name);
	return 0;
}

/*
 * Thread: serve the best node requests of the ikcd via a message queue.
 */
void *csda_best_node_server_thread(void *arg)
{
	struct bn_request req;
	struct bn_response resp;
	char app_name[APP_SIZE], best_node[NODE_SIZE];
	int server_id, client_id;

	(void)arg;
	cs_block_signals_for_thread();

	server_id = msgget(CS_MSQ_SERVER_KEY, S_IRWXU | S_IWGRP | S_IWOTH | IPC_CREAT);
	if (server_id == -1)
		cs_log_exit(CS_LOG, "csda: unable to create the message queue\n");

	for (;;) {
		ssize_t n = msgrcv(server_id, &req, sizeof(req.msg), 0, 0);

		if (cs_should_exit())
			break;
		if (n < 0)
			continue;
		req.msg[sizeof(req.msg) - 1] = '\0';
		if (sscanf(req.msg, "%d %256s", &client_id, app_name) != 2)
			continue;

		/* not registered or nothing known: the local node executes it */
		if (csda_best_node_for_app(app_name, best_node) < 0)
			snprintf(best_node, sizeof(best_node), "%s", cs_hostname());
		else if (strcmp(best_node, cs_hostname()))
			cs_log_err(CS_LOG, "best node for %s is %s\n", app_name, best_node);

		resp.mtype = 1;
		snprintf(resp.msg, sizeof(resp.msg), "%s", best_node);
		msgsnd(client_id, &resp, sizeof(resp.msg), IPC_NOWAIT);
	}
	msgctl(server_id, IPC_RMID, NULL);
	return NULL;
}
