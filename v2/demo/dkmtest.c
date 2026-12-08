/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * dkmtest: exercise the kernel-ikcd interface (kii) without ikcd.
 *
 *   dkmtest syscall        is dkmctl() there at all?
 *   dkmtest info [pid]     DKM_GET_INFO
 *   dkmtest map [node]     register as ikcd, exec a child and answer the
 *                          kernel's MAP request with "node" (default: this
 *                          node, so the child runs locally)
 *   dkmtest stall          register, exec a child and never answer: the
 *                          exec must fall back to local after the timeout
 *   dkmtest die            register, exec a child, exit without answering:
 *                          the kernel must fail the request and unregister
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>

#include "dkmctl.h"

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static pid_t spawn_child(void)
{
	pid_t pid = fork();

	if (pid == 0) {
		char *argv[] = { "/bin/echo", "child: exec done", NULL };

		execv(argv[0], argv);
		_exit(127);
	}
	return pid;
}

static int test_map(const char *mode, const char *answer)
{
	char node[DKM_NODE_LEN], app[DKM_PATH_LEN];
	struct dkm_req_argv a;
	struct timespec to = { 5, 0 };
	sigset_t set;
	int32_t pid = 0, req = 0;
	uint32_t id = 0, dlen = 0;
	int status = 0, sig;
	double t0;
	pid_t child;

	gethostname(node, sizeof(node));
	if (!answer)
		answer = node;
	/* print at the end, so the console does not add to the times */
	setvbuf(stdout, NULL, _IOFBF, 8192);

	sigemptyset(&set);
	sigaddset(&set, SIGUSR2);
	sigprocmask(SIG_BLOCK, &set, NULL);

	if (dkmctl(DKM_IKCD_REG, 0, 0, NULL)) {
		perror("DKM_IKCD_REG");
		return 1;
	}
	t0 = now();
	child = spawn_child();

	if (!strcmp(mode, "die")) {
		usleep(200000);
		printf("dkmtest: exiting with the request pending\n");
		fflush(stdout);
		_exit(0);	/* parent of the child goes away, too */
	}
	if (!strcmp(mode, "stall")) {
		waitpid(child, &status, 0);
		printf("dkmtest: child done after %.2f s without an answer, status %d\n",
		       now() - t0, WEXITSTATUS(status));
		dkmctl(DKM_IKCD_UNREG, 0, 0, NULL);
		return WEXITSTATUS(status);
	}

	sig = sigtimedwait(&set, NULL, &to);
	if (sig != SIGUSR2) {
		printf("dkmtest: FAIL no SIGUSR2 from the kernel (got %d, errno %d %s, %.2f s)\n",
		       sig, errno, strerror(errno), now() - t0);
		return 1;
	}

	memset(&a, 0, sizeof(a));
	a.arg0 = DKM_ARG(&pid);
	a.arg1 = DKM_ARG(&req);
	a.arg2 = DKM_ARG(&id);
	a.arg3 = DKM_ARG(&dlen);
	if (dkmctl(DKM_GET_REQ, 0, 0, &a) != 0) {
		printf("dkmtest: FAIL DKM_GET_REQ found nothing\n");
		return 1;
	}
	printf("dkmtest: GET_REQ  pid %d req %d id %u\n", pid, req, id);

	memset(&a, 0, sizeof(a));
	a.arg0 = DKM_ARG(app);
	a.arg5 = id;
	if (dkmctl(DKM_GET_ARGS, pid, req, &a)) {
		perror("DKM_GET_ARGS");
		return 1;
	}
	printf("dkmtest: GET_ARGS app \"%s\"\n", app);

	memset(&a, 0, sizeof(a));
	a.arg0 = DKM_ARG(answer);
	a.arg5 = id;
	if (dkmctl(DKM_PUT_RESP, pid, req, &a)) {
		perror("DKM_PUT_RESP");
		return 1;
	}
	printf("dkmtest: PUT_RESP node \"%s\"\n", answer);
	printf("dkmtest: round trip %.1f ms\n", (now() - t0) * 1000);

	/*
	 * Answered with this node: nothing else may be pending. Answered with
	 * another node: the kernel now asks for the process to be created
	 * there; nobody does, so it must fall back to a local exec.
	 */
	{
		int32_t pid2 = 0, req2 = 0;
		int more;

		usleep(100000);
		memset(&a, 0, sizeof(a));
		a.arg0 = DKM_ARG(&pid2);
		a.arg1 = DKM_ARG(&req2);
		more = dkmctl(DKM_GET_REQ, 0, 0, &a);
		printf("dkmtest: GET_REQ again -> %d, req %d (1 = nothing pending)\n",
		       more, req2);
		if (strcmp(answer, node) ? req2 != DKM_REQ_PROC_CREAT : more != 1)
			return 1;
	}

	waitpid(child, &status, 0);
	printf("dkmtest: child pid %d (asked as pid %d) exit status %d, %.3f s\n",
	       (int)child, pid, WEXITSTATUS(status), now() - t0);
	dkmctl(DKM_IKCD_UNREG, 0, 0, NULL);
	return child == pid && req == DKM_REQ_MAP && !status ? 0 : 1;
}

int main(int argc, char **argv)
{
	const char *mode = argc > 1 ? argv[1] : "syscall";

	if (!strcmp(mode, "syscall")) {
		int ret = dkmctl(9999, 0, 0, NULL);

		printf("dkmctl(9999) = %d, errno %d (%s)\n", ret, errno, strerror(errno));
		return errno == ENOSYS;
	}
	if (!strcmp(mode, "info")) {
		struct dkm_req_argv a = { .arg0 = DKM_ARG(NULL) };
		struct dkm_info info;

		a.arg0 = DKM_ARG(&info);
		if (dkmctl(DKM_GET_INFO, argc > 2 ? atoi(argv[2]) : 0, 0, &a)) {
			perror("DKM_GET_INFO");
			return 1;
		}
		printf("role %u o_node %s o_pid %d r_node %s r_pid %d file %s\n",
		       info.role, info.o_node, info.o_pid, info.r_node, info.r_pid,
		       info.file_name);
		return 0;
	}
	if (!strcmp(mode, "map") || !strcmp(mode, "stall") || !strcmp(mode, "die"))
		return test_map(mode, argc > 2 ? argv[2] : NULL);

	fprintf(stderr, "usage: dkmtest syscall|info [pid]|map [node]|stall|die\n");
	return 2;
}
