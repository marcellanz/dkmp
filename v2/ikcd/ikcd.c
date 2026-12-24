/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ikcd, inter kernel communication daemon
 *
 * Gives the kernel a way to talk to the kernels of other nodes.
 *
 *   kernel request collector (the main thread)
 *       woken by SIGUSR2 from the kernel; fetches the pending requests with
 *       dkmctl(), answers MAP requests with the help of the csd and puts
 *       all others on a pending_out queue
 *   outgoing request workers
 *       send a request to its node, repeat it if no response arrives, and
 *       tell the kernel the result
 *   incoming request collector
 *       receives the packets of other nodes on UDP port 7876 and puts them
 *       on the pending_in queue
 *   incoming request workers
 *       check a request against the backlog list, hand it to the kernel
 *       and send the response
 *
 * One thing differs from the picture in the thesis: every outgoing worker
 * has its own queue, and all requests that concern the same process go to
 * the same worker. A worker sends one request at a time, so the requests
 * of one process arrive in the order the kernel issued them.
 *
 * How many queues and workers there are, when a request is repeated and how
 * many the pending_in queue holds can be changed at any time, see
 * ikc_config_thread().
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <arpa/inet.h>

#include "../csd/csp.h"
#include "../include/cs.h"
#include "../include/ikc.h"
#include "ikcbl.h"
#include "ikcc.h"
#include "ikcl.h"
#include "ikcp.h"
#include "ikcq.h"
#include "ikcr.h"

struct ikc_config ikc_config = IKC_CONFIG_DEFAULT;

static struct ikc_queue_head ikc_qh_pending_out[IKC_MAX_WORKERS];
static struct ikc_queue_head ikc_qh_pending_in;
static struct ikc_backlog_head ikc_backlog_lst;
static int ikc_in_sockfd = -1;

/* what the monitor reports */
static int ikc_monitor;
static int ikc_in_busy;
static unsigned int ikc_stat_repeats, ikc_stat_out, ikc_stat_in, ikc_stat_refused;

/*
 * Free a request and everything that hangs on it.
 */
void ikc_free_request(struct ikc_request *req)
{
	if (!req)
		return;
	free(req->data);
	free(req->resp_packet);
	free(req);
}

/*
 * Send one request and wait for its response, with repetitions. Returns 0
 * if the other node answered.
 */
static int ikc_send_request(int sockfd, struct ikc_request *request,
			    unsigned char thread_id, unsigned short *seq_nbr)
{
	unsigned int attempts, max_attempts;

	max_attempts = request->req == IKC_PROC_CREAT_REQ ? IKC_MAX_ATTEMPTS
							  : IKC_MAX_ATTEMPTS_RUNNING;
	*seq_nbr = (*seq_nbr + 1) & IKC_SEQ_MASK;
	request->seq_nbr = *seq_nbr;
	for (attempts = 0; attempts < max_attempts; attempts++) {
		if (attempts)
			__sync_fetch_and_add(&ikc_stat_repeats, 1);
		if (ikcr_proceed_outgoing_request(sockfd, request, thread_id) == 0)
			return 0;
		ikc_log_debug("out req %d to %s: no response, attempt %u\n", request->req,
			      ikcr_destination(request), attempts + 1);
	}
	request->status = ETIMEDOUT;
	return -1;
}

/*
 * Put the response to the kernel. What that means depends on the request;
 * requests the kernel does not wait for are only logged when they fail.
 */
static void ikc_respond_to_kernel(int sockfd, struct ikc_request *request,
				  unsigned char thread_id, unsigned short *seq_nbr)
{
	struct ikc_request go;
	struct dkm_req_argv a;
	int32_t r_pid;

	memset(&a, 0, sizeof(a));
	a.arg5 = request->id;

	switch (request->req) {
	case IKC_PROC_CREAT_REQ:
		r_pid = request->r_pid;
		a.arg0 = DKM_ARG(&r_pid);
		a.arg3 = request->status;
		if (request->status) {
			dkmctl(DKM_PUT_RESP, request->o_pid, request->req, &a);
			ikc_log_err(IKC_LOG, "%s could not create %s: %s\n",
				    request->u.creat.r_node, request->u.creat.file_name,
				    strerror(request->status));
			break;
		}
		/*
		 * The process is prepared on the other node. If our kernel
		 * still waits for it, its task becomes the shadow task and
		 * the process may start; if it gave up, the process is dropped.
		 */
		memset(&go, 0, sizeof(go));
		go.req = IKC_PROC_GO_REQ;
		go.go = dkmctl(DKM_PUT_RESP, request->o_pid, request->req, &a) == 0;
		go.r_pid = r_pid;
		go.o_pid = request->o_pid;
		strcpy(go.r_node, request->u.creat.r_node);
		strcpy(go.o_node, ikc_this_node);
		if (ikc_send_request(sockfd, &go, thread_id, seq_nbr) < 0 || go.status) {
			ikc_log_err(IKC_LOG, "%s did not start pid %d\n", go.r_node, (int)r_pid);
			if (go.go) {
				/* end the shadow task as if the process had been killed */
				memset(&a, 0, sizeof(a));
				a.arg0 = SIGKILL;
				dkmctl(DKM_REMOTE_EXIT, request->o_pid, 0, &a);
			}
		}
		break;
	case IKC_SYSCALL_REQ:
		/* a response is put only if the request could not be delivered */
		if (!request->status)
			break;
		if (!request->u.sc.noreply) {
			a.arg3 = request->status;
			dkmctl(DKM_PUT_RESP, request->u.sc.r_pid, request->req, &a);
		}
		if (request->status == ESRCH) {
			ikc_log_err(IKC_LOG, "shadow task %s:%d is gone, killing pid %d\n",
				    request->u.sc.node, (int)request->u.sc.pid,
				    (int)request->u.sc.r_pid);
			kill(request->u.sc.r_pid, SIGKILL);
		}
		break;
	default:
		if (request->status && request->status != ESRCH)
			ikc_log_err(IKC_LOG, "request %d to %s failed: %s\n", request->req,
				    ikcr_destination(request), strerror(request->status));
		break;
	}
}

/*
 * Thread: handle the requests of one outgoing request queue.
 */
static void *ikc_out_request_worker(void *arg)
{
	unsigned char thread_id = (unsigned char)(long)arg;
	struct ikc_queue_head *queue = &ikc_qh_pending_out[thread_id - 1];
	struct ikc_request *request;
	unsigned short seq_nbr;
	int sockfd;

	sockfd = socket(AF_INET, SOCK_DGRAM, 0);
	if (sockfd < 0)
		ikc_log_exit(IKC_LOG, "ikc_out_request_worker: unable to get a free socket\n");
	/* do not start where a previous ikcd on this node may have stopped */
	seq_nbr = (unsigned short)(time(NULL) * 7 + getpid() + thread_id * 131) & IKC_SEQ_MASK;

	for (;;) {
		/* wait until a new request is queued on the pending_out queue */
		ikcq_wait_request(queue, &request, 0);
		__sync_fetch_and_add(&ikc_stat_out, 1);
		ikc_send_request(sockfd, request, thread_id, &seq_nbr);
		ikc_log_debug("out req %d to %s -> status %d\n", request->req,
			      ikcr_destination(request), request->status);
		ikc_respond_to_kernel(sockfd, request, thread_id, &seq_nbr);
		ikc_free_request(request);
		ikcq_request_done(queue);
	}
	return NULL;
}

/*
 * Thread: incoming request collector.
 */
static void *ikc_incoming_request_collector(void *arg)
{
	static char packet[IKC_MAX_PACKET];
	struct sockaddr_in cliaddr;
	struct ikc_request *request;
	socklen_t cli_len;
	int n;

	(void)arg;
	for (;;) {
		if (ikc_sock_read_timeout(ikc_in_sockfd, 1000) <= 0) {
			ikcc_reap_stale();
			continue;
		}
		cli_len = sizeof(cliaddr);
		n = recvfrom(ikc_in_sockfd, packet, sizeof(packet), 0,
			     (struct sockaddr *)&cliaddr, &cli_len);
		if (n < 0)
			continue;
		request = ikcr_unpack_incoming_request(&cliaddr, cli_len, packet, n);
		if (!request)
			continue;	/* invalid packets are discarded */
		if (ikcq_queue_request(&ikc_qh_pending_in, request) < 0) {
			/* no room: as if it had been lost, the sender repeats it */
			ikc_stat_refused++;
			ikc_free_request(request);
		}
	}
	return NULL;
}

/*
 * Thread: handle a request from the incoming request queue.
 */
static void *ikc_in_request_worker(void *arg)
{
	struct ikc_request *request;
	int worker = (int)(long)arg;

	for (;;) {
		/* wait until a new request is queued on the pending_in queue */
		ikcq_wait_request(&ikc_qh_pending_in, &request, worker);
		if (ikcbl_check_request(&ikc_backlog_lst, request, ikc_in_sockfd) != IKCBL_NEW) {
			ikc_free_request(request);
			continue;
		}
		__sync_fetch_and_add(&ikc_in_busy, 1);
		__sync_fetch_and_add(&ikc_stat_in, 1);
		ikcr_proceed_incoming_request(request);
		ikcr_respond_to_client(ikc_in_sockfd, request);
		ikcbl_request_done(&ikc_backlog_lst, request);
		__sync_fetch_and_sub(&ikc_in_busy, 1);
	}
	return NULL;
}

/*
 * Thread: the monitor. Twice a second it sends one datagram with the state
 * of the queues and workers to the multicast group of the csd:
 *
 *   | version | IKC_STATS | 0 (16) | node | queues (8) |
 *   per outgoing queue: | waiting (16) | peak (16) | busy (8) |
 *   | pending_in waiting (16) | peak (16) | busy workers (8) | workers (8) |
 *   | repeated (32) | sent (32) | received (32) | pending in the kernel (16) |
 *   the settings: | out (8) | repeat, ms (16) | room (16) |
 *   | refused by a full pending_in (32) |
 *
 * There are more queues than the setting says while one that was taken out
 * of use still holds requests.
 */
static void *ikc_monitor_thread(void *arg)
{
	struct sockaddr_in addr;
	unsigned char buf[256], ttl = 1;
	unsigned int v, pending;
	int len[IKC_MAX_WORKERS], peak[IKC_MAX_WORKERS], busy[IKC_MAX_WORKERS];
	int in_len, in_peak, in_busy, sockfd, queues, i, n;
	char line[128];
	FILE *f;

#define PUT16(x) do { v = (x); buf[n++] = v >> 8; buf[n++] = v; } while (0)
#define PUT32(x) do { v = (x); buf[n++] = v >> 24; buf[n++] = v >> 16; \
		      buf[n++] = v >> 8; buf[n++] = v; } while (0)
	(void)arg;
	sockfd = socket(AF_INET, SOCK_DGRAM, 0);
	setsockopt(sockfd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(IKC_STATS_PORT);
	inet_aton(CSD_MCAST_GROUP, &addr.sin_addr);

	for (;;) {
		usleep(IKC_STATS_INTERVAL_MS * 1000);
		n = 0;
		buf[n++] = IKC_VERSION;
		buf[n++] = IKC_STATS;
		PUT16(0);
		PUT16(strlen(ikc_this_node));
		memcpy(buf + n, ikc_this_node, strlen(ikc_this_node));
		n += strlen(ikc_this_node);
		queues = ikc_config.out;
		for (i = 0; i < IKC_MAX_WORKERS; i++) {
			ikcq_look(&ikc_qh_pending_out[i], &len[i], &peak[i], &busy[i]);
			if (i >= queues && (len[i] || busy[i]))
				queues = i + 1;
		}
		buf[n++] = queues;
		for (i = 0; i < queues; i++) {
			PUT16(len[i]);
			PUT16(peak[i]);
			buf[n++] = busy[i];
		}
		ikcq_look(&ikc_qh_pending_in, &in_len, &in_peak, &in_busy);
		PUT16(in_len);
		PUT16(in_peak);
		buf[n++] = ikc_in_busy;
		buf[n++] = ikc_config.in;
		PUT32(ikc_stat_repeats);
		PUT32(ikc_stat_out);
		PUT32(ikc_stat_in);
		pending = 0;
		f = fopen("/proc/dkm", "r");
		if (f) {
			while (fgets(line, sizeof(line), f))
				if (sscanf(line, "requests_pending: %u", &pending) == 1)
					break;
			fclose(f);
		}
		PUT16(pending);
		buf[n++] = ikc_config.out;
		PUT16(ikc_config.repeat_ms);
		PUT16(ikc_config.room);
		PUT32(ikc_stat_refused);
		sendto(sockfd, buf, n, 0, (struct sockaddr *)&addr, sizeof(addr));
	}
#undef PUT16
#undef PUT32
	return NULL;
}

/*
 * Bring the queues to the settings. Workers are created when they are first
 * needed; one that is not needed any more finishes its queue and sleeps.
 */
static void ikc_apply_config(const struct ikc_config *config)
{
	static int out_workers, in_workers;
	pthread_t tid;

	while (out_workers < config->out &&
	       !pthread_create(&tid, NULL, ikc_out_request_worker, (void *)(long)(out_workers + 1)))
		out_workers++;
	while (in_workers < config->in &&
	       !pthread_create(&tid, NULL, ikc_in_request_worker, (void *)(long)in_workers))
		in_workers++;
	if (!out_workers || !in_workers)
		ikc_log_exit(IKC_LOG, "unable to create threads\n");
	ikc_config = *config;
	if (ikc_config.out > out_workers)	/* no queue without a worker */
		ikc_config.out = out_workers;
	if (ikc_config.in > in_workers)
		ikc_config.in = in_workers;
	ikcq_configure(&ikc_qh_pending_in, ikc_config.in, ikc_config.room);
}

static int ikc_setting(const char *settings, const char *name, int min, int max, int dflt)
{
	const char *p = strstr(settings, name);
	int v = p ? atoi(p + strlen(name)) : dflt;

	return v < min ? min : v > max ? max : v;
}

/*
 * Thread: once a second, ask the csd of this node for the settings of the
 * queues. Anybody can change them there:
 *
 *   csm node1 set .config.ikcd out=1 repeat=5000
 *
 * An answer without a value means the defaults, no answer no change.
 */
static void *ikc_config_thread(void *arg)
{
	static const struct ikc_config dflt = IKC_CONFIG_DEFAULT;
	struct sockaddr_in addr;
	struct ikc_config config;
	char packet[MAXLINE], settings[VSIZE], type, err;
	int sockfd, len, n;

	(void)arg;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(CSD_PORT);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sockfd = socket(AF_INET, SOCK_DGRAM, 0);

	for (;; sleep(1)) {
		/* an answer that came too late last time */
		while (recvfrom(sockfd, packet, sizeof(packet), MSG_DONTWAIT, NULL, NULL) >= 0)
			;
		len = csp_pack_dbreq_packet(packet, sizeof(packet), IKC_CONFIG_KEY, NULL, CS_GET);
		if (sendto(sockfd, packet, len, 0, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
		    ikc_sock_read_timeout(sockfd, 1000) <= 0)
			continue;
		n = recvfrom(sockfd, packet, sizeof(packet), 0, NULL, NULL);
		if (n < 0 || csp_unpack_resp_packet(packet, n, &type, &err, settings,
						    sizeof(settings)) < 0)
			continue;
		config.out = ikc_setting(settings, "out=", 1, IKC_MAX_WORKERS, dflt.out);
		config.in = ikc_setting(settings, "in=", 1, IKC_MAX_WORKERS, dflt.in);
		config.repeat_ms = ikc_setting(settings, "repeat=", 100, 10000, dflt.repeat_ms);
		config.room = ikc_setting(settings, "room=", 0, 1000, dflt.room);
		if (memcmp(&config, &ikc_config, sizeof(config))) {
			ikc_apply_config(&config);
			ikc_log_err(IKC_LOG, "out=%d in=%d repeat=%d room=%d\n", ikc_config.out,
				    ikc_config.in, ikc_config.repeat_ms, ikc_config.room);
		}
	}
	return NULL;
}

/* all requests about one process have to go through the same worker */
static unsigned int ikc_conversation(const struct ikc_request *request)
{
	switch (request->req) {
	case IKC_PROC_CREAT_REQ:	return request->u.creat.o_pid;
	case IKC_SYSCALL_REQ:		return request->u.sc.pid;
	case IKC_CANCEL_REQ:		return request->u.cancel.pid;
	case IKC_EXIT_REQ:		return request->u.exit.pid;
	case IKC_SYSCALL_RET_REQ:	return request->u.sr.pid;
	case IKC_SIGNAL_REQ:		return request->u.sig.pid;
	}
	return 0;
}

/*
 * The queue for a request: the one that still holds a request about the
 * same process, so that they stay in order when the number of queues is
 * changed, and otherwise one after the other by process.
 */
static struct ikc_queue_head *ikc_out_queue(unsigned int conversation)
{
	int i;

	for (i = 0; i < IKC_MAX_WORKERS; i++)
		if (ikcq_has_conversation(&ikc_qh_pending_out[i], conversation))
			return &ikc_qh_pending_out[i];
	return &ikc_qh_pending_out[conversation % ikc_config.out];
}

/*
 * Get the pending requests and their arguments from the kernel.
 */
static int ikc_get_request_from_kernel(void)
{
	char app_name[IKC_MAX_FILE_LEN], best_node[IKC_MAX_NODE_LEN];
	struct ikc_request *request;
	struct dkm_req_argv rq_argv;
	int32_t o_pid, req;
	uint32_t id, data_len;
	int error;

	for (;;) {
		memset(&rq_argv, 0, sizeof(rq_argv));
		rq_argv.arg0 = DKM_ARG(&o_pid);
		rq_argv.arg1 = DKM_ARG(&req);
		rq_argv.arg2 = DKM_ARG(&id);
		rq_argv.arg3 = DKM_ARG(&data_len);
		error = dkmctl(DKM_GET_REQ, 0, 0, &rq_argv);
		if (error == 1)		/* no pending request found */
			return 0;
		if (error < 0)
			return -1;

		memset(&rq_argv, 0, sizeof(rq_argv));
		rq_argv.arg5 = id;

		if (req == MAP_REQ) {
			rq_argv.arg0 = DKM_ARG(app_name);
			if (dkmctl(DKM_GET_ARGS, o_pid, req, &rq_argv) < 0)
				continue;	/* the task has given up */
			ikcr_best_node_for_app(app_name, best_node);
			ikc_log_debug("map %s (pid %d) -> %s\n", app_name, o_pid, best_node);
			rq_argv.arg0 = DKM_ARG(best_node);
			dkmctl(DKM_PUT_RESP, o_pid, req, &rq_argv);
			continue;
		}

		/* prepare buffers for the arguments, then get them */
		request = calloc(1, sizeof(*request));
		if (!request || (data_len && !(request->data = malloc(data_len))))
			ikc_log_exit(IKC_LOG, "ikc_get_request_from_kernel: unable to malloc\n");
		request->req = req;
		request->id = id;
		request->o_pid = o_pid;
		request->data_len = data_len;
		strcpy(request->o_node, ikc_this_node);
		rq_argv.arg0 = DKM_ARG(&request->u);
		rq_argv.arg1 = DKM_ARG(request->data);
		rq_argv.arg2 = data_len;
		if (dkmctl(DKM_GET_ARGS, o_pid, req, &rq_argv) < 0) {
			ikc_free_request(request);
			continue;
		}
		if (req == IKC_EXIT_REQ)
			ikcc_forget(request->u.exit.r_pid);

		/* inform a working thread to process the queued request */
		request->conversation = ikc_conversation(request);
		ikcq_queue_request(ikc_out_queue(request->conversation), request);
	}
}

/*
 * Daemonize this process.
 */
static int ikc_daemonize(void)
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
 * The main line: initialization, thread creation, and then the kernel
 * request collector.
 */
int main(int argc, char **argv)
{
	struct sockaddr_in servaddr;
	struct timespec tick = { 1, 0 };
	sigset_t wait_mask;
	pthread_t tid;
	int i, sig, as_daemon = 0, on = 1;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-d"))
			as_daemon = 1;
		else if (!strcmp(argv[i], "-v"))
			ikc_debug = 1;
		else if (!strcmp(argv[i], "-m"))
			ikc_monitor = 1;
	}
	if (as_daemon)
		ikc_daemonize();
	ikc_log_init(as_daemon);

	if (gethostname(ikc_this_node, sizeof(ikc_this_node) - 1) < 0)
		ikc_log_exit(IKC_LOG, "unable to get the name of this node\n");

	/* the kernel's signal and the termination signals are for the main thread */
	sigemptyset(&wait_mask);
	sigaddset(&wait_mask, SIGUSR2);
	sigaddset(&wait_mask, SIGTERM);
	sigaddset(&wait_mask, SIGINT);
	pthread_sigmask(SIG_BLOCK, &wait_mask, NULL);

	ikc_in_sockfd = socket(AF_INET, SOCK_DGRAM, 0);
	if (ikc_in_sockfd < 0)
		ikc_log_exit(IKC_LOG, "unable to get a free socket\n");
	setsockopt(ikc_in_sockfd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
	memset(&servaddr, 0, sizeof(servaddr));
	servaddr.sin_family = AF_INET;
	servaddr.sin_addr.s_addr = htonl(INADDR_ANY);
	servaddr.sin_port = htons(IKC_PORT);
	if (bind(ikc_in_sockfd, (struct sockaddr *)&servaddr, sizeof(servaddr)) < 0)
		ikc_log_exit(IKC_LOG, "unable to bind port %d: %s\n", IKC_PORT, strerror(errno));

	ikcq_init(&ikc_qh_pending_in);
	for (i = 0; i < IKC_MAX_WORKERS; i++)
		ikcq_init(&ikc_qh_pending_out[i]);
	ikcbl_init_bl(&ikc_backlog_lst);
	ikcc_init();

	/* create threads */
	pthread_create(&tid, NULL, ikc_incoming_request_collector, NULL);
	ikc_apply_config(&(struct ikc_config)IKC_CONFIG_DEFAULT);
	pthread_create(&tid, NULL, ikc_config_thread, NULL);
	if (ikc_monitor)
		pthread_create(&tid, NULL, ikc_monitor_thread, NULL);

	if (dkmctl(DKM_IKCD_REG, getpid(), 0, NULL) < 0)
		ikc_log_exit(IKC_LOG, "unable to register with the kernel: %s\n", strerror(errno));
	ikc_log_err(IKC_LOG, "registered on %s, pid %d\n", ikc_this_node, (int)getpid());

	for (;;) {
		/* wait for the signal from the kernel; look once a second anyway */
		sig = sigtimedwait(&wait_mask, NULL, &tick);
		if (sig == SIGTERM || sig == SIGINT)
			break;
		if (ikc_get_request_from_kernel() < 0)
			ikc_log_exit(IKC_LOG, "unexpected error in ikc_get_request_from_kernel()\n");
	}

	dkmctl(DKM_IKCD_UNREG, 0, 0, NULL);
	ikc_log_err(IKC_LOG, "unregistered, terminating\n");
	return 0;
}
