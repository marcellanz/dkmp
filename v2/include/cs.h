/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * cs.h: the main cs header file
 *
 * Constants of the capability and system information service (csd, csm).
 * Values are those of the 1999 implementation unless noted.
 */
#ifndef CS_H
#define CS_H

#define MAXLINE			4096
#define CSD_PORT		7678
#define CSD_MCAST_GROUP		"224.0.1.178"
#define CSD_UPDATERATE		5000000		/* usec; was 10 s */
#define CSD_HELLORATE		2000000		/* usec; was 5 s */
#define CSD_REQ_TIMEOUT		1		/* s to wait for a response; was 5 */
#define CSD_ALIVE_TIMEOUT	10		/* s without hello until a node is dropped (new) */
#define KSIZE			512
#define VSIZE			256
#define NODE_SIZE		65
#define APP_SIZE		257

#define CSP_MAXPACKET_SIZE	65535

#define CS_DEF_DB_REQ_PATH	"./def_req.rc"
#define CS_REGISTERED_APPS_PATH	"./reg_apps.rc"
#define CS_DB_DUMP_PATH		"/tmp/db_dump"

/* packet types */
#define CS_HELLO	1
#define CS_REQ		2
#define CS_CAP		3
#define CS_VER		2	/* 1 in 1999: host byte order, hello without "active" */

/* request types */
#define CS_SET		1
#define CS_GET		2
#define CS_DEL		3
#define CS_LS		4
#define CS_NOP		5
#define CS_CAPEXEC	6

/* response types and error codes */
#define CS_RESP_SUCC	1
#define CS_RESP_ERR	2
#define CS_RESP_WDATA	3
#define CS_RESP_NDATA	4

#define CS_PACKET_HDR_SIZE	2
#define CSP_REQ_HDR_SIZE	3

#define ECS_NOENTRY	1
#define ECS_NOCHILDS	2
#define ECS_NOVALUE	3
#define ECS_NOLEAF	4
#define ECS_INVALIDKEY	5

/* message queues between ikcd and csd (best node requests) */
#define CS_MSQ_SERVER_KEY	7768
#define CS_MSQ_CLIENT_KEY	6877
#define MSQ_MAX_NAME		257
#define MSQ_MAX_NODE		65

#define CS_LOG		0

#endif
