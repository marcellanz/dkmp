/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ikc.h: the main ikc header file
 *
 * Inter kernel communication: constants, the request structure and the
 * packets ikcd's exchange on UDP port 7876.
 */
#ifndef IKC_H
#define IKC_H

#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/types.h>

#include "dkmctl.h"

#define IKC_PORT		7876
#define IKC_LOG			0
#define IKC_VERSION		2	/* 1 in 1999: host byte order, two packet types */
#define IKC_MAX_PACKET		(64 * 1024)
#define IKC_PACKET_HDR_LEN	4	/* version, type, request id */

/*
 * Packet types. A request type is also the DKM_REQ_* value the kernel uses
 * for it, as in 1999.
 */
#define IKC_PROC_CREAT_REQ	DKM_REQ_PROC_CREAT	/* 10 */
#define IKC_SYSCALL_REQ		DKM_REQ_SYSCALL		/* 11 */
#define IKC_PROC_GO_REQ		12	/* start or drop a prepared process */
#define IKC_SYSCALL_RET_REQ	DKM_REQ_SYSCALL_RET	/* 13 */
#define IKC_SIGNAL_REQ		DKM_REQ_SIGNAL		/* 14 */
#define IKC_CANCEL_REQ		DKM_REQ_CANCEL		/* 15 */
#define IKC_EXIT_REQ		DKM_REQ_EXIT		/* 16 */

/*
 * Not part of the protocol between ikcd's: with -m an ikcd reports the state
 * of its queues to the csd multicast group twice a second, for whoever
 * watches the network (the hub of the browser demo does).
 */
#define IKC_STATS		40
#define IKC_STATS_PORT		7877
#define IKC_STATS_INTERVAL_MS	500

#define IKC_PROC_CREAT_RESP	30	/* pid on the remote node, or -errno */
#define IKC_RESP		31	/* status of any other request */

#define IKC_MAX_NODE_LEN	DKM_NODE_LEN
#define IKC_MAX_FILE_LEN	DKM_PATH_LEN

#define IKC_MAX_ATTEMPTS	4	/* 2 in 1999; for a process creation */
/*
 * Once a process runs on another node, a request about it that is given up
 * leaves one side waiting forever. Those are repeated much longer.
 */
#define IKC_MAX_ATTEMPTS_RUNNING 30
#define IKC_MSQ_ALARM		1
#define IKC_GO_TIMEOUT		10	/* s a prepared process waits to be started */
#define IKC_LATE_MAX		5	/* s a delayed request can still be under way */

/*
 * The queues can be changed while the ikcd runs. Once a second it asks its
 * csd for this key; the value holds any of the settings, for example
 * "out=1 in=2 repeat=5000 room=4". What is missing has its default.
 */
#define IKC_CONFIG_KEY		".config.ikcd"
#define IKC_MAX_WORKERS		8	/* in each direction; at most IKC_THREAD_MASK */

struct ikc_config {
	int out;	/* outgoing queues, each with its worker */
	int in;		/* incoming workers, on one queue */
	int repeat_ms;	/* a request without a response is repeated after this */
	int room;	/* requests the incoming queue holds, 0: any number */
};

#define IKC_CONFIG_DEFAULT	{ 3, 3, 1000, 0 }	/* repeat: 5 s in 1999 */
extern struct ikc_config ikc_config;

/* request number: | 16 bit host id | 6 bit thread id | 10 bit sequence | */
#define IKC_SEQ_BITS		10
#define IKC_SEQ_MASK		0x03ff
#define IKC_THREAD_MASK		0x3f

/*
 * A request, on its way from the kernel to another node (outgoing) or from
 * another node to the kernel (incoming).
 */
struct ikc_request {
	struct sockaddr_in cliaddr;	/* incoming: address of the sender */
	socklen_t cli_len;
	unsigned int request_nbr;
	unsigned short host_id;
	unsigned char thread_id;
	unsigned short seq_nbr;

	int req;			/* IKC_*_REQ */
	unsigned int conversation;	/* outgoing: the process it is about */
	uint32_t id;			/* outgoing: id of the kernel's request */
	char o_node[IKC_MAX_NODE_LEN];	/* node the process comes from */
	char r_node[IKC_MAX_NODE_LEN];	/* node the process runs on */
	pid_t o_pid;
	pid_t r_pid;

	/* the arguments, by request type */
	union {
		struct dkm_proc_creat creat;
		struct dkm_syscall sc;
		struct dkm_sysret sr;
		struct dkm_signal sig;
		struct dkm_cancel cancel;
		struct dkm_exit exit;
	} u;
	char *data;			/* argument block, I/O data */
	uint32_t data_len;
	int go;				/* IKC_PROC_GO_REQ: start (1) or drop (0) */

	/* the response */
	int status;			/* 0 or errno */
	char *resp_packet;		/* incoming: kept for the backlog list */
	int resp_len;
};

void ikc_free_request(struct ikc_request *req);

/*
 * The request queues. Several threads work on a queue, so all operations
 * are synchronized.
 */
struct ikc_request_queue {
	struct ikc_request *req_struct;
	struct ikc_request_queue *next;
	struct ikc_request_queue *prev;
};

struct ikc_queue_head {
	struct ikc_request_queue *queue;
	pthread_mutex_t mutex;
	pthread_cond_t cond;
	pthread_cond_t parked;	/* workers that are not needed sleep here */
	int workers;	/* workers that may take requests: those with a lower number */
	int room;	/* requests that find a place, 0: any number */
	int len;	/* requests waiting */
	int peak;	/* most that waited since the last look */
	int busy;	/* outgoing: the worker is at work on a request ... */
	unsigned int conversation;	/* ... about this process */
};

#endif
