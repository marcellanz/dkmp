/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ikcbl, inter kernel communication backlog list
 *
 * UDP may lose a request or its response. The sender then repeats the
 * request, and without a memory the receiver would execute it a second
 * time: a read() would return the next bytes instead of the lost ones.
 *
 * The backlog list holds the last request of every sending thread, known
 * by host id and thread id. A request with the sequence number of that
 * last one is a repetition and gets the stored response. In 1999 a request
 * entered the list when it was done; it now enters before it is worked on,
 * so a repetition that arrives in the meantime is not run in parallel, and
 * a request that is older than the last one is dropped instead of being
 * executed late.
 *
 * A node that was restarted counts from somewhere else, and to us that looks
 * old in one half of all cases. A request cannot be under way for long,
 * though: if the thread has been silent for IKC_LATE_MAX seconds, the number
 * is not late but the first one of a new life. The sender repeats its request
 * every second, so it gets through even if the node was back faster.
 */
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>

#include "ikcbl.h"
#include "ikcl.h"

void ikcbl_init_bl(struct ikc_backlog_head *list_head)
{
	list_head->list = NULL;
	pthread_mutex_init(&list_head->mutex, NULL);
}

static time_t ikcbl_now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec;
}

static void ikcbl_unlink(struct ikc_backlog_head *list_head, struct ikc_backlog_list *e)
{
	if (e->next)
		e->next->prev = e->prev;
	if (e->prev)
		e->prev->next = e->next;
	else
		list_head->list = e->next;
}

/*
 * Look a new request up. IKCBL_NEW: the request has been put on the list
 * (replacing the last one of its thread) and belongs to the list from now
 * on; the caller processes it and calls ikcbl_request_done(). Otherwise
 * the caller still owns the request and frees it.
 */
int ikcbl_check_request(struct ikc_backlog_head *list_head, struct ikc_request *request,
			int sockfd)
{
	struct ikc_backlog_list *e;
	time_t now = ikcbl_now();
	unsigned int ahead;
	int ret = IKCBL_NEW;

	pthread_mutex_lock(&list_head->mutex);
	for (e = list_head->list; e; e = e->next)
		if (e->request->host_id == request->host_id &&
		    e->request->thread_id == request->thread_id)
			break;

	if (e) {
		ahead = (request->seq_nbr - e->request->seq_nbr) & IKC_SEQ_MASK;
		if (ahead == 0) {
			e->when = now;
			if (e->done && e->request->req == request->req) {
				sendto(sockfd, e->request->resp_packet, e->request->resp_len, 0,
				       (struct sockaddr *)&request->cliaddr, request->cli_len);
				ret = IKCBL_REPEAT;
			} else {
				ret = IKCBL_DROP;
			}
		} else if (ahead > (IKC_SEQ_MASK + 1) / 2 && now - e->when < IKC_LATE_MAX) {
			ret = IKCBL_DROP;	/* an old request that was delayed */
		} else if (e->done) {
			/* a new request: forget the thread's last one */
			ikcbl_unlink(list_head, e);
			ikc_free_request(e->request);
			free(e);
			e = NULL;
		} else {
			/* still at work on the last one; let the sender repeat */
			ret = IKCBL_DROP;
		}
	}
	if (ret == IKCBL_NEW) {
		e = calloc(1, sizeof(*e));
		if (!e)
			ikc_log_exit(IKC_LOG, "ikcbl_check_request: unable to malloc\n");
		e->request = request;
		e->when = now;
		e->next = list_head->list;
		if (e->next)
			e->next->prev = e;
		list_head->list = e;
	}
	pthread_mutex_unlock(&list_head->mutex);
	return ret;
}

/*
 * The request has been processed and answered; its response can be
 * repeated from now on.
 */
void ikcbl_request_done(struct ikc_backlog_head *list_head, struct ikc_request *request)
{
	struct ikc_backlog_list *e;

	pthread_mutex_lock(&list_head->mutex);
	for (e = list_head->list; e; e = e->next) {
		if (e->request == request) {
			e->done = 1;
			/* the response is all that is needed from now on */
			free(request->data);
			request->data = NULL;
			break;
		}
	}
	pthread_mutex_unlock(&list_head->mutex);
}
