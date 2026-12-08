/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * csd, capability and system information daemon
 *
 * Four threads around one database:
 *
 *   receive_packets     answers database and capability requests and takes
 *                       in the hello packets of the other nodes
 *   send_hello_packets  announces this node to the multicast group
 *   update_db           keeps the database current: local values from
 *                       /proc, values asked from the other nodes, and the
 *                       nodes that are able to run the registered programs
 *   best_node           the distribution arbiter, asked by ikcd
 *
 * There is no master: every node collects what it needs by itself.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "../include/cs.h"
#include "csc.h"
#include "csd.h"
#include "csda.h"
#include "csdb.h"
#include "csl.h"
#include "csp.h"

static volatile sig_atomic_t cs_threads_should_exit;
static volatile sig_atomic_t cs_dump_requested;
static pthread_t tid_packets, tid_hello, tid_update, tid_best_node;

int cs_should_exit(void)
{
	return cs_threads_should_exit;
}

/*
 * Timeout helper for recvfrom calls.
 */
static int cs_sock_read_timeout(int fd, int sec)
{
	struct timeval tv = { sec, 0 };
	fd_set rset;

	FD_ZERO(&rset);
	FD_SET(fd, &rset);
	return select(fd + 1, &rset, NULL, NULL, &tv);
}

/*
 * The address of a node: the source address of its hello packets if we
 * have seen one, the name service otherwise.
 */
static int cs_node_address(const char *node_name, struct sockaddr_in *addr)
{
	char key[KSIZE], *val;
	struct hostent *hptr;

	memset(addr, 0, sizeof(*addr));
	addr->sin_family = AF_INET;
	addr->sin_port = htons(CSD_PORT);

	snprintf(key, sizeof(key), ".alive.%s.addr", node_name);
	if (csdb_get_value_for_key(key, &val) == 0) {
		int ok = inet_aton(val, &addr->sin_addr);

		free(val);
		if (ok)
			return 0;
	}
	hptr = gethostbyname(node_name);
	if (!hptr || hptr->h_addrtype != AF_INET)
		return -1;
	memcpy(&addr->sin_addr, hptr->h_addr_list[0], sizeof(addr->sin_addr));
	return 0;
}

/*
 * Send one request to the csd of a node and wait for the response.
 * Returns the length of the response, or -1; a node that does not answer
 * is removed from the alive nodes.
 */
static int cs_request(const char *node_name, const char *req, int req_len,
		      char *resp, size_t resp_size)
{
	struct sockaddr_in nodeaddr;
	int sockfd, n;

	if (cs_node_address(node_name, &nodeaddr) < 0)
		return -1;
	sockfd = socket(AF_INET, SOCK_DGRAM, 0);
	if (sockfd < 0)
		return -1;
	if (sendto(sockfd, req, req_len, 0, (struct sockaddr *)&nodeaddr,
		   sizeof(nodeaddr)) < 0) {
		close(sockfd);
		cs_log_err(CS_LOG, "unable to send a request to %s, I skip the request\n",
			   node_name);
		return -1;
	}
	if (cs_sock_read_timeout(sockfd, CSD_REQ_TIMEOUT) <= 0) {
		close(sockfd);
		cs_log_err(CS_LOG, "node %s did not respond, I remove it from alive nodes\n",
			   node_name);
		csc_node_not_alive(node_name);
		return -1;
	}
	n = recvfrom(sockfd, resp, resp_size, 0, NULL, NULL);
	close(sockfd);
	return n;
}

/*
 * Ask a node if it is able to execute an application with the given
 * requirements. Returns 1 or 0, -1 on error.
 */
int cs_do_cap_request_for_node(const char *node_name, const char *requirements)
{
	char req[MAXLINE], resp[MAXLINE], data[16];
	char resp_type, resp_err;
	int len, n;

	len = csp_pack_capreq_packet(req, sizeof(req), CS_CAPEXEC, requirements);
	if (len < 0)
		return -1;
	n = cs_request(node_name, req, len, resp, sizeof(resp));
	if (n < 0 || csp_unpack_resp_packet(resp, n, &resp_type, &resp_err, data,
					    sizeof(data)) < 0)
		return -1;
	if (resp_err != CS_RESP_SUCC)
		return -1;
	return data[0] == '1';
}

/*
 * Ask a node for the value of a key and store it in our database.
 */
int cs_do_db_request_for_node(const char *node_name, const char *key)
{
	char req[MAXLINE], resp[MAXLINE], data[MAXLINE];
	char resp_type, resp_err;
	int len, n;

	len = csp_pack_dbreq_packet(req, sizeof(req), key, NULL, CS_GET);
	if (len < 0)
		return -1;
	n = cs_request(node_name, req, len, resp, sizeof(resp));
	if (n < 0)
		return -1;
	if (csp_unpack_resp_packet(resp, n, &resp_type, &resp_err, data, sizeof(data)) < 0 ||
	    resp_err != CS_RESP_SUCC)
		return 0;	/* the node answers but has no such value */
	csdb_set_value_for_key(key, data);
	return 0;
}

/*
 * Thread: update system information, capabilities and best node information.
 */
static void *cs_update_db(void *arg)
{
	(void)arg;
	cs_block_signals_for_thread();

	while (!cs_should_exit()) {
		csc_set_dynamic_values();
		csc_expire_alive_nodes();
		csc_do_def_req_for_alive_nodes();
		csc_update_cap_nodes_for_apps();
		usleep(CSD_UPDATERATE);
	}
	return NULL;
}

/*
 * Thread: periodically send hello packets to the csd multicast group.
 */
static void *cs_send_hello_loop(void *arg)
{
	struct sockaddr_in servaddr;
	struct cs_hello hello;
	char packet[512], key[KSIZE], *val;
	static const char *const subs[] = { "avg1", "avg5", "avg15", "active" };
	char *fields[4];
	unsigned char ttl = 1, loop = 1;
	int sockfd, len, i;

	(void)arg;
	cs_block_signals_for_thread();

	memset(&servaddr, 0, sizeof(servaddr));
	servaddr.sin_family = AF_INET;
	servaddr.sin_port = htons(CSD_PORT);
	inet_aton(CSD_MCAST_GROUP, &servaddr.sin_addr);

	sockfd = socket(AF_INET, SOCK_DGRAM, 0);
	setsockopt(sockfd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
	/* we want to see our own hello: that is how a node learns it is alive */
	setsockopt(sockfd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

	fields[0] = hello.loadavg1;
	fields[1] = hello.loadavg5;
	fields[2] = hello.loadavg15;
	fields[3] = hello.active;

	while (!cs_should_exit()) {
		int complete = 1;

		csc_set_load();
		memset(&hello, 0, sizeof(hello));
		snprintf(hello.node, sizeof(hello.node), "%s", cs_hostname());
		for (i = 0; i < 4; i++) {
			snprintf(key, sizeof(key), ".node.%s.load.%s", cs_hostname(), subs[i]);
			if (csdb_get_value_for_key(key, &val) < 0) {
				complete = 0;
				break;
			}
			snprintf(fields[i], 32, "%s", val);
			free(val);
		}
		if (complete) {
			len = csp_pack_hello_packet(packet, sizeof(packet), &hello);
			if (len > 0)
				sendto(sockfd, packet, len, 0, (struct sockaddr *)&servaddr,
				       sizeof(servaddr));
		}
		usleep(CSD_HELLORATE);
	}
	close(sockfd);
	return NULL;
}

/*
 * Proceed a request to the local csdb.
 */
static void cs_proceed_db_request(int sockfd, struct sockaddr *cliaddr, socklen_t len,
				  const char *packet, size_t packet_len)
{
	char key[KSIZE], value[MAXLINE], *response = NULL;
	static char resp[CSP_MAXPACKET_SIZE];
	char req_type;
	int resp_len, ok = 0;

	if (csp_unpack_dbreq_request(packet, packet_len, &req_type, key, sizeof(key),
				     value, sizeof(value)) == 0 &&
	    csdb_is_valid_key(key)) {
		switch (req_type) {
		case CS_SET:
			ok = value[0] && csdb_set_value_for_key(key, value) == 0;
			break;
		case CS_GET:
			ok = csdb_get_value_for_key(key, &response) == 0;
			break;
		case CS_DEL:
			ok = csdb_remove_from_key(key) == 0;
			break;
		case CS_LS:
			ok = csdb_get_child_names_for_key(key, NULL, &response) > 0;
			break;
		}
	}
	if (ok && response)
		resp_len = csp_pack_resp_packet(resp, sizeof(resp), CS_RESP_WDATA,
						CS_RESP_SUCC, response);
	else
		resp_len = csp_pack_resp_packet(resp, sizeof(resp), CS_RESP_NDATA,
						ok ? CS_RESP_SUCC : CS_RESP_ERR, NULL);
	sendto(sockfd, resp, resp_len, 0, cliaddr, len);
	free(response);
}

/*
 * Proceed a capability request for the local node.
 */
static void cs_proceed_cap_request(int sockfd, struct sockaddr *cliaddr, socklen_t len,
				   const char *packet, size_t packet_len)
{
	char data[MAXLINE], resp[16], req_type;
	int resp_len, ret = -1;

	if (csp_unpack_capreq_packet(packet, packet_len, &req_type, data, sizeof(data)) == 0 &&
	    req_type == CS_CAPEXEC)
		ret = csc_cap_to_exec(data);
	if (ret < 0)
		resp_len = csp_pack_resp_packet(resp, sizeof(resp), CS_RESP_NDATA,
						CS_RESP_ERR, NULL);
	else
		resp_len = csp_pack_resp_packet(resp, sizeof(resp), CS_RESP_WDATA,
						CS_RESP_SUCC, ret ? "1" : "0");
	sendto(sockfd, resp, resp_len, 0, cliaddr, len);
}

/*
 * Proceed a hello packet: save the information about the sending node.
 */
static void cs_proceed_hello(const char *packet, size_t len, const struct sockaddr_in *from)
{
	struct cs_hello h;
	char key[KSIZE];

	if (csp_unpack_hello_packet(packet, len, &h) < 0 || strchr(h.node, '.'))
		return;
	if (!csc_node_is_alive(h.node))
		cs_log_err(CS_LOG, "detected node: %s\n", h.node);

	snprintf(key, sizeof(key), ".alive.%s.loadavg1", h.node);
	csdb_set_value_for_key(key, h.loadavg1);
	snprintf(key, sizeof(key), ".alive.%s.loadavg5", h.node);
	csdb_set_value_for_key(key, h.loadavg5);
	snprintf(key, sizeof(key), ".alive.%s.loadavg15", h.node);
	csdb_set_value_for_key(key, h.loadavg15);
	snprintf(key, sizeof(key), ".alive.%s.active", h.node);
	csdb_set_value_for_key(key, h.active);
	snprintf(key, sizeof(key), ".alive.%s.addr", h.node);
	csdb_set_value_for_key(key, inet_ntoa(from->sin_addr));
}

/*
 * Thread: receive packets on CSD_PORT, for the local address and for the
 * csd multicast group.
 */
static void *cs_receive_packets(void *arg)
{
	struct sockaddr_in servaddr, cliaddr;
	struct ip_mreq mreq;
	static char packet[CSP_MAXPACKET_SIZE];
	char cs_version, cs_type;
	socklen_t len;
	int sockfd, n, on = 1;

	(void)arg;
	cs_block_signals_for_thread();

	sockfd = socket(AF_INET, SOCK_DGRAM, 0);
	setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
	memset(&servaddr, 0, sizeof(servaddr));
	servaddr.sin_family = AF_INET;
	servaddr.sin_addr.s_addr = htonl(INADDR_ANY);
	servaddr.sin_port = htons(CSD_PORT);
	if (bind(sockfd, (struct sockaddr *)&servaddr, sizeof(servaddr)) < 0)
		cs_log_exit(CS_LOG, "unable to bind port %d: %s\n", CSD_PORT, strerror(errno));

	inet_aton(CSD_MCAST_GROUP, &mreq.imr_multiaddr);
	mreq.imr_interface.s_addr = htonl(INADDR_ANY);
	if (setsockopt(sockfd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0)
		cs_log_err(CS_LOG, "unable to join multicast group %s: %s\n",
			   CSD_MCAST_GROUP, strerror(errno));

	while (!cs_should_exit()) {
		if (cs_sock_read_timeout(sockfd, 1) <= 0)
			continue;
		len = sizeof(cliaddr);
		n = recvfrom(sockfd, packet, sizeof(packet), 0, (struct sockaddr *)&cliaddr, &len);
		if (n < 0 || csp_det_packet_type(packet, n, &cs_version, &cs_type) < 0)
			continue;
		if (cs_version != CS_VER) {
			cs_log_err(CS_LOG, "cs_receive_packets: invalid version\n");
			continue;
		}
		switch (cs_type) {
		case CS_HELLO:
			cs_proceed_hello(packet, n, &cliaddr);
			break;
		case CS_REQ:
			cs_proceed_db_request(sockfd, (struct sockaddr *)&cliaddr, len, packet, n);
			break;
		case CS_CAP:
			cs_proceed_cap_request(sockfd, (struct sockaddr *)&cliaddr, len, packet, n);
			break;
		default:
			break;	/* unknown packets are discarded */
		}
	}
	close(sockfd);
	return NULL;
}

/*
 * Daemonize this process.
 */
static int cs_daemonize(void)
{
	pid_t pid = fork();

	if (pid < 0)
		return -1;
	if (pid != 0)
		exit(0);
	setsid();
	umask(0);
	return 0;
}

/*
 * Signals: SIGTERM and SIGINT dump the database and end the daemon,
 * SIGHUP only dumps the database to /tmp/db_dump.
 */
static void cs_on_signal(int sig)
{
	if (sig == SIGHUP)
		cs_dump_requested = 1;
	else
		cs_threads_should_exit = 1;
}

static void cs_install_handler(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = cs_on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
}

/*
 * The threads leave the termination signals to the main thread.
 */
void cs_block_signals_for_thread(void)
{
	sigset_t block_mask;

	sigemptyset(&block_mask);
	sigaddset(&block_mask, SIGQUIT);
	sigaddset(&block_mask, SIGINT);
	sigaddset(&block_mask, SIGTERM);
	sigaddset(&block_mask, SIGHUP);
	pthread_sigmask(SIG_BLOCK, &block_mask, NULL);
}

int main(int argc, char **argv)
{
	int as_daemon = argc == 2 && !strcmp(argv[1], "-d");

	if (as_daemon)
		cs_daemonize();
	cs_log_init(as_daemon);

	csdb_init();
	cs_install_handler();

	csc_scan_libs();
	csc_set_dynamic_values();
	csc_read_default_db_requests_from_file(CS_DEF_DB_REQ_PATH);
	csc_read_registered_apps_from_file(CS_REGISTERED_APPS_PATH);

	pthread_create(&tid_packets, NULL, cs_receive_packets, NULL);
	pthread_create(&tid_hello, NULL, cs_send_hello_loop, NULL);
	pthread_create(&tid_update, NULL, cs_update_db, NULL);
	pthread_create(&tid_best_node, NULL, csda_best_node_server_thread, NULL);

	/* wait for signals */
	while (!cs_should_exit()) {
		pause();
		if (cs_dump_requested) {
			cs_dump_requested = 0;
			csc_dump_db_to_file(CS_DB_DUMP_PATH, ".");
			cs_log_err(CS_LOG, "SIGHUP received, I dumped the database to %s\n",
				   CS_DB_DUMP_PATH);
		}
	}

	cs_log_err(CS_LOG, "termination signal received, I'll terminate\n");
	csc_dump_db_to_file(CS_DB_DUMP_PATH, ".");
	pthread_join(tid_update, NULL);
	pthread_join(tid_hello, NULL);
	pthread_join(tid_packets, NULL);
	/* the best node thread sleeps in msgrcv(): take its queue away */
	pthread_cancel(tid_best_node);
	pthread_join(tid_best_node, NULL);
	msgctl(msgget(CS_MSQ_SERVER_KEY, 0), IPC_RMID, NULL);
	return 0;
}
