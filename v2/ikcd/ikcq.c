/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ikcq, inter kernel communication request queues
 *
 * FIFO queues, kept as a ring of doubly linked elements so that both the
 * head and the tail are at hand. head->queue is the oldest element.
 */
#include <stdlib.h>

#include "ikcl.h"
#include "ikcq.h"

void ikcq_init(struct ikc_queue_head *head)
{
	head->queue = NULL;
	head->len = head->peak = 0;
	pthread_mutex_init(&head->mutex, NULL);
	pthread_cond_init(&head->cond, NULL);
}

/* dequeue with the mutex held */
static struct ikc_request *ikcq_take(struct ikc_queue_head *head)
{
	struct ikc_request_queue *e = head->queue;
	struct ikc_request *req;

	if (!e)
		return NULL;
	if (e->next == e) {
		head->queue = NULL;
	} else {
		e->prev->next = e->next;
		e->next->prev = e->prev;
		head->queue = e->next;
	}
	req = e->req_struct;
	free(e);
	head->len--;
	return req;
}

/*
 * Append a request and tell a working thread about it.
 */
int ikcq_queue_request(struct ikc_queue_head *head, struct ikc_request *req)
{
	struct ikc_request_queue *e = malloc(sizeof(*e));

	if (!e)
		ikc_log_exit(IKC_LOG, "ikcq_queue_request: unable to malloc\n");
	e->req_struct = req;

	pthread_mutex_lock(&head->mutex);
	if (!head->queue) {
		e->next = e->prev = e;
		head->queue = e;
	} else {
		e->next = head->queue;
		e->prev = head->queue->prev;
		e->prev->next = e;
		e->next->prev = e;
	}
	if (++head->len > head->peak)
		head->peak = head->len;
	pthread_cond_signal(&head->cond);
	pthread_mutex_unlock(&head->mutex);
	return 0;
}

/*
 * How many requests wait, and the most that waited since this was last
 * asked.
 */
void ikcq_look(struct ikc_queue_head *head, int *len, int *peak)
{
	pthread_mutex_lock(&head->mutex);
	*len = head->len;
	*peak = head->peak;
	head->peak = head->len;
	pthread_mutex_unlock(&head->mutex);
}

/*
 * Take the oldest request. Returns -1 if the queue is empty.
 */
int ikcq_dequeue_request(struct ikc_queue_head *head, struct ikc_request **req)
{
	pthread_mutex_lock(&head->mutex);
	*req = ikcq_take(head);
	pthread_mutex_unlock(&head->mutex);
	return *req ? 0 : -1;
}

/*
 * Take the oldest request; sleep on the condition variable while there is
 * none.
 */
void ikcq_wait_request(struct ikc_queue_head *head, struct ikc_request **req)
{
	pthread_mutex_lock(&head->mutex);
	while (!(*req = ikcq_take(head)))
		pthread_cond_wait(&head->cond, &head->mutex);
	pthread_mutex_unlock(&head->mutex);
}
