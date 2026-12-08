/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _CSDA_H
#define _CSDA_H
/*
 * csda.h, capability and system information distribution arbiter header file
 */

#include "../include/cs.h"

/* best node request, sent by ikcd over the message queue */
struct bn_request {
	long mtype;
	char msg[MSQ_MAX_NAME + 16];	/* "<client queue id> <application path>" */
};

/* best node response */
struct bn_response {
	long mtype;
	char msg[MSQ_MAX_NODE];
};

void *csda_best_node_server_thread(void *arg);
double csda_calc_bench(const char *node);
int csda_best_node_for_app(const char *app_name, char *node_name);

#endif
