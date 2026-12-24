/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _IKCBL_H
#define _IKCBL_H
/*
 * ikcbl.h, inter kernel communication backlog header file
 */

#include "../include/ikc.h"

struct ikc_backlog_list {
	struct ikc_request *request;	/* the last request of one sending thread */
	int done;			/* its response is ready to be repeated */
	time_t when;			/* when it was last received, CLOCK_MONOTONIC */
	struct ikc_backlog_list *next;
	struct ikc_backlog_list *prev;
};

struct ikc_backlog_head {
	struct ikc_backlog_list *list;
	pthread_mutex_t mutex;
};

#define IKCBL_NEW	0	/* never seen: process it */
#define IKCBL_REPEAT	1	/* seen and answered: the response was sent again */
#define IKCBL_DROP	2	/* in work right now, or older than the last one */

void ikcbl_init_bl(struct ikc_backlog_head *list_head);
int ikcbl_check_request(struct ikc_backlog_head *list_head, struct ikc_request *request,
			int sockfd);
void ikcbl_request_done(struct ikc_backlog_head *list_head, struct ikc_request *request);

#endif
