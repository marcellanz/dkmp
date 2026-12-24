/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _IKCQ_H
#define _IKCQ_H
/*
 * ikcq.h, inter kernel communication queue header file
 */

#include "../include/ikc.h"

void ikcq_init(struct ikc_queue_head *head);
int ikcq_queue_request(struct ikc_queue_head *head, struct ikc_request *req);
int ikcq_dequeue_request(struct ikc_queue_head *head, struct ikc_request **req);
void ikcq_wait_request(struct ikc_queue_head *head, struct ikc_request **req, int worker);
void ikcq_request_done(struct ikc_queue_head *head);
int ikcq_has_conversation(struct ikc_queue_head *head, unsigned int conversation);
void ikcq_configure(struct ikc_queue_head *head, int workers, int room);
void ikcq_look(struct ikc_queue_head *head, int *len, int *peak, int *busy);

#endif
