/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ikcr, inter kernel communication request functions
 *
 * What has to be done with a request on its way out (kernel -> network)
 * and on its way in (network -> kernel).
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../csd/csda.h"
#include "../include/cs.h"
#include "ikcc.h"
#include "ikcl.h"
#include "ikcp.h"
#include "ikcr.h"

char ikc_this_node[IKC_MAX_NODE_LEN];

/*
 * The request number: 16 bit of the sender's address, 6 bit thread id and
 * 10 bit sequence number. It names a request uniquely for the backlog list.
 */
unsigned int ikcr_pack_request_number(const struct sockaddr_in *cliaddr,
				      unsigned short request_id)
{
	return (ntohl(cliaddr->sin_addr.s_addr) << 16) | request_id;
}

unsigned short ikcr_pack_request_id(unsigned char thread_id, unsigned short seq_number)
{
	return ((thread_id & IKC_THREAD_MASK) << IKC_SEQ_BITS) | (seq_number & IKC_SEQ_MASK);
}

unsigned short ikcr_unpack_req_id(unsigned int request_nbr)
{
	return request_nbr & 0x0000ffff;
}

unsigned short ikcr_unpack_host_id(unsigned int request_nbr)
{
	return request_nbr >> 16;
}

unsigned char ikcr_unpack_thread_id(unsigned int request_nbr)
{
	return (request_nbr >> IKC_SEQ_BITS) & IKC_THREAD_MASK;
}

unsigned short ikcr_unpack_seq_number(unsigned int request_nbr)
{
	return request_nbr & IKC_SEQ_MASK;
}

/* the node an outgoing request has to be sent to */
const char *ikcr_destination(const struct ikc_request *request)
{
	switch (request->req) {
	case IKC_PROC_CREAT_REQ:	return request->u.creat.r_node;
	case IKC_PROC_GO_REQ:		return request->r_node;
	case IKC_SYSCALL_REQ:		return request->u.sc.node;
	case IKC_SYSCALL_RET_REQ:	return request->u.sr.node;
	case IKC_SIGNAL_REQ:		return request->u.sig.node;
	case IKC_CANCEL_REQ:		return request->u.cancel.node;
	case IKC_EXIT_REQ:		return request->u.exit.node;
	}
	return "";
}

/*
 * The address of the ikcd on a node. Names are looked up once.
 */
static int ikcr_node_address(const char *node, struct sockaddr_in *addr)
{
	static struct {
		char node[IKC_MAX_NODE_LEN];
		struct in_addr addr;
	} cache[32];
	static pthread_mutex_t cache_mutex = PTHREAD_MUTEX_INITIALIZER;
	struct addrinfo hints, *res = NULL;
	int i, found = 0;

	memset(addr, 0, sizeof(*addr));
	addr->sin_family = AF_INET;
	addr->sin_port = htons(IKC_PORT);

	pthread_mutex_lock(&cache_mutex);
	for (i = 0; i < 32 && cache[i].node[0]; i++) {
		if (!strcmp(cache[i].node, node)) {
			addr->sin_addr = cache[i].addr;
			found = 1;
			break;
		}
	}
	if (!found) {
		memset(&hints, 0, sizeof(hints));
		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_DGRAM;
		if (getaddrinfo(node, NULL, &hints, &res) == 0 && res) {
			addr->sin_addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
			found = 1;
			if (i < 32) {
				snprintf(cache[i].node, sizeof(cache[i].node), "%s", node);
				cache[i].addr = addr->sin_addr;
			}
		}
		if (res)
			freeaddrinfo(res);
	}
	pthread_mutex_unlock(&cache_mutex);
	return found ? 0 : -1;
}

/*
 * Proceed an outgoing request: send it to its node and wait for the
 * response. Returns 0 if a response arrived (request->status holds it),
 * -1 if the timer expired.
 */
int ikcr_proceed_outgoing_request(int sockfd, struct ikc_request *request,
				  unsigned char thread_id)
{
	static __thread char packet[IKC_MAX_PACKET];
	const char *node = ikcr_destination(request);
	struct sockaddr_in servaddr;
	unsigned short request_id, resp_id;
	char version, type;
	int len, n;

	if (ikcr_node_address(node, &servaddr) < 0) {
		ikc_log_err(IKC_LOG, "unknown node %s\n", node);
		request->status = EHOSTUNREACH;
		return 0;	/* no use trying again */
	}
	request_id = ikcr_pack_request_id(thread_id, request->seq_nbr);
	len = ikcp_pack_request(packet, sizeof(packet), request_id, request);
	if (len < 0) {
		request->status = EMSGSIZE;
		return 0;
	}
	if (sendto(sockfd, packet, len, 0, (struct sockaddr *)&servaddr, sizeof(servaddr)) < 0) {
		ikc_log_err(IKC_LOG, "sendto %s: %s\n", node, strerror(errno));
		return -1;
	}

	/* wait for the response to this very request */
	for (;;) {
		if (ikc_sock_read_timeout(sockfd, ikc_config.repeat_ms) <= 0)
			return -1;
		n = recvfrom(sockfd, packet, sizeof(packet), 0, NULL, NULL);
		if (n < 0)
			return -1;
		if (ikcp_det_packet_type(packet, n, &version, &type, &resp_id) < 0 ||
		    version != IKC_VERSION || resp_id != request_id)
			continue;	/* a late response to an earlier request */
		if (ikcp_unpack_response(packet, n, request) < 0)
			continue;
		return 0;
	}
}

/*
 * Create a request structure from a received packet.
 */
struct ikc_request *ikcr_unpack_incoming_request(const struct sockaddr_in *cliaddr,
						 socklen_t cli_len, const char *packet,
						 int len)
{
	struct ikc_request *request;
	unsigned short request_id;
	char version, type;

	if (ikcp_det_packet_type(packet, len, &version, &type, &request_id) < 0) {
		ikc_log_err(IKC_LOG, "received too short packet\n");
		return NULL;
	}
	if (version != IKC_VERSION) {
		ikc_log_err(IKC_LOG, "received packet with invalid version\n");
		return NULL;
	}
	request = calloc(1, sizeof(*request));
	if (!request)
		ikc_log_exit(IKC_LOG, "ikcr_unpack_incoming_request: unable to malloc\n");
	request->req = type;
	if (ikcp_unpack_request(packet, len, request) < 0) {
		ikc_log_err(IKC_LOG, "received malformed or unknown packet, type %d\n", type);
		ikc_free_request(request);
		return NULL;
	}
	request->cliaddr = *cliaddr;
	request->cli_len = cli_len;
	request->request_nbr = ikcr_pack_request_number(cliaddr, request_id);
	request->host_id = ikcr_unpack_host_id(request->request_nbr);
	request->thread_id = ikcr_unpack_thread_id(request->request_nbr);
	request->seq_nbr = ikcr_unpack_seq_number(request->request_nbr);
	return request;
}

/*
 * Proceed an incoming request: have the local kernel (or, for process
 * creation and signals, the local system) do what the other node asks for.
 * The result is left in request->status and request->r_pid.
 */
int ikcr_proceed_incoming_request(struct ikc_request *request)
{
	struct dkm_req_argv a;
	int ret = 0;

	memset(&a, 0, sizeof(a));
	switch (request->req) {
	case IKC_PROC_CREAT_REQ:
		ret = ikcc_create(request);
		if (ret > 0) {
			request->r_pid = ret;
			ret = 0;
		}
		break;
	case IKC_PROC_GO_REQ:
		ret = -ikcc_go(request->r_pid, request->o_node, request->o_pid, request->go);
		break;
	case IKC_SYSCALL_REQ:
		/* a distributed task wants its shadow task to do something */
		snprintf(request->u.sc.node, sizeof(request->u.sc.node), "%s", ikc_this_node);
		a.arg0 = DKM_ARG(&request->u.sc);
		a.arg1 = DKM_ARG(request->data);
		a.arg2 = request->data_len;
		if (dkmctl(DKM_RSYSCALL, request->o_pid, 0, &a) < 0)
			ret = -errno;
		break;
	case IKC_SYSCALL_RET_REQ:
		/* the result for a distributed task that waits in the kernel */
		snprintf(request->u.sr.node, sizeof(request->u.sr.node), "%s", ikc_this_node);
		a.arg0 = DKM_ARG(&request->u.sr);
		a.arg1 = DKM_ARG(request->data);
		a.arg2 = request->data_len;
		a.arg5 = request->u.sr.cookie;
		if (dkmctl(DKM_PUT_RESP, request->r_pid, DKM_REQ_SYSCALL, &a) < 0)
			ret = -errno;
		break;
	case IKC_SIGNAL_REQ:
		ret = -ikcc_signal(request->r_pid, request->o_node, request->o_pid,
				   request->u.sig.sig);
		break;
	case IKC_CANCEL_REQ:
		a.arg0 = request->u.cancel.cookie;
		if (dkmctl(DKM_CANCEL, request->o_pid, 0, &a) < 0)
			ret = -errno;
		break;
	case IKC_EXIT_REQ:
		a.arg0 = (uint32_t)request->u.exit.status;
		if (dkmctl(DKM_REMOTE_EXIT, request->o_pid, 0, &a) < 0)
			ret = -errno;
		break;
	default:
		ret = -EINVAL;
		break;
	}
	request->status = -ret;
	ikc_log_debug("in  req %d o_pid %d r_pid %d -> status %d\n", request->req,
		      (int)request->o_pid, (int)request->r_pid, request->status);
	return ret;
}

/*
 * Send the response back to the client. The packet is kept with the
 * request so the backlog list can repeat it.
 */
int ikcr_respond_to_client(int sockfd, struct ikc_request *request)
{
	char packet[64];
	int len;

	len = ikcp_pack_response(packet, sizeof(packet),
				 ikcr_unpack_req_id(request->request_nbr), request);
	if (len < 0)
		return -1;
	request->resp_packet = malloc(len);
	if (!request->resp_packet)
		return -1;
	memcpy(request->resp_packet, packet, len);
	request->resp_len = len;
	sendto(sockfd, packet, len, 0, (struct sockaddr *)&request->cliaddr, request->cli_len);
	return 0;
}

/*
 * csd <-> ikcd communication for the MAP request: the csd knows the best
 * node for an application. Falls back to this node if the csd does not
 * answer within a second.
 */
int ikcr_best_node_for_app(const char *appname, char *best_node)
{
	static int client_id = -1;
	struct bn_request req;
	struct bn_response resp;
	int server_id, i;

	snprintf(best_node, IKC_MAX_NODE_LEN, "%s", ikc_this_node);

	server_id = msgget(CS_MSQ_SERVER_KEY, 0);
	if (server_id < 0)
		return -1;	/* no csd */
	if (client_id < 0)
		client_id = msgget(CS_MSQ_CLIENT_KEY, S_IRWXU | S_IWGRP | S_IWOTH | IPC_CREAT);
	if (client_id < 0) {
		ikc_log_err(IKC_LOG, "ikcr_best_node_for_app: unable to create a message queue\n");
		return -1;
	}
	/* an answer that came too late last time */
	while (msgrcv(client_id, &resp, sizeof(resp.msg), 0, IPC_NOWAIT) >= 0)
		;

	req.mtype = 1;
	snprintf(req.msg, sizeof(req.msg), "%d %s", client_id, appname);
	if (msgsnd(server_id, &req, sizeof(req.msg), IPC_NOWAIT) < 0)
		return -1;
	for (i = 0; i < IKC_MSQ_ALARM * 1000; i++) {
		if (msgrcv(client_id, &resp, sizeof(resp.msg), 0, IPC_NOWAIT) >= 0) {
			resp.msg[sizeof(resp.msg) - 1] = '\0';
			if (resp.msg[0])
				snprintf(best_node, IKC_MAX_NODE_LEN, "%s", resp.msg);
			return 0;
		}
		usleep(1000);
	}
	ikc_log_err(IKC_LOG, "ikcr_best_node_for_app: no answer from csd for %s\n", appname);
	return -1;
}
