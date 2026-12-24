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
	head->len = head->peak = head->busy = head->room = 0;
	head->workers = 1;
	pthread_mutex_init(&head->mutex, NULL);
	pthread_cond_init(&head->cond, NULL);
	pthread_cond_init(&head->parked, NULL);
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
 * Append a request and tell a working thread about it. Returns -1 if the
 * queue is full; the caller still owns the request then.
 */
int ikcq_queue_request(struct ikc_queue_head *head, struct ikc_request *req)
{
	struct ikc_request_queue *e;

	pthread_mutex_lock(&head->mutex);
	if (head->room && head->len >= head->room) {
		pthread_mutex_unlock(&head->mutex);
		return -1;
	}
	e = malloc(sizeof(*e));
	if (!e)
		ikc_log_exit(IKC_LOG, "ikcq_queue_request: unable to malloc\n");
	e->req_struct = req;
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
 * How many requests wait, the most that waited since this was last asked,
 * and whether an outgoing worker is busy.
 */
void ikcq_look(struct ikc_queue_head *head, int *len, int *peak, int *busy)
{
	pthread_mutex_lock(&head->mutex);
	*busy = head->busy;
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
 * none, or while this worker is one more than the queue is to have.
 */
void ikcq_wait_request(struct ikc_queue_head *head, struct ikc_request **req, int worker)
{
	pthread_mutex_lock(&head->mutex);
	for (;;) {
		if (worker >= head->workers)
			pthread_cond_wait(&head->parked, &head->mutex);
		else if ((*req = ikcq_take(head)))
			break;
		else
			pthread_cond_wait(&head->cond, &head->mutex);
	}
	head->busy = 1;
	head->conversation = (*req)->conversation;
	pthread_mutex_unlock(&head->mutex);
}

/* the only worker of an outgoing queue is done with its request */
void ikcq_request_done(struct ikc_queue_head *head)
{
	pthread_mutex_lock(&head->mutex);
	head->busy = 0;
	pthread_mutex_unlock(&head->mutex);
}

/*
 * Does the queue or its worker hold a request about this process?
 */
int ikcq_has_conversation(struct ikc_queue_head *head, unsigned int conversation)
{
	struct ikc_request_queue *e;
	int found;

	pthread_mutex_lock(&head->mutex);
	found = head->busy && head->conversation == conversation;
	for (e = head->queue; e && !found; e = e->next == head->queue ? NULL : e->next)
		found = e->req_struct->conversation == conversation;
	pthread_mutex_unlock(&head->mutex);
	return found;
}

/*
 * Change the number of workers and the room. Both groups of sleeping
 * workers look at once whether they are in the right one.
 */
void ikcq_configure(struct ikc_queue_head *head, int workers, int room)
{
	pthread_mutex_lock(&head->mutex);
	head->workers = workers;
	head->room = room;
	pthread_cond_broadcast(&head->cond);
	pthread_cond_broadcast(&head->parked);
	pthread_mutex_unlock(&head->mutex);
}
