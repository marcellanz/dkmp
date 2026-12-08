/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ikcc, inter kernel communication children
 *
 * The processes this node runs for other nodes. In 1999 this was one line:
 * the process creation request was answered with the pid 76.
 *
 * A process is created in two steps. PROC_CREAT forks a child that waits
 * on a pipe; its pid is the response. Only when the origin node has turned
 * its task into the shadow task does it send PROC_GO, and the child calls
 * execve(). If the origin node gave up in the meantime, the child is told
 * to go away, so a program can never run on both nodes.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "ikcc.h"
#include "ikcl.h"

#define IKCC_MAX_CHILDREN	128

static struct ikcc_child {
	pid_t r_pid;
	pid_t o_pid;
	char o_node[IKC_MAX_NODE_LEN];
	int go_fd;		/* write end of the pipe the child waits on, -1 once started */
	time_t created;
} children[IKCC_MAX_CHILDREN];
static pthread_mutex_t children_mutex = PTHREAD_MUTEX_INITIALIZER;

void ikcc_init(void)
{
	struct sigaction sa;

	/* nobody waits for the children: the kernel reports their exit */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = SIG_IGN;
	sa.sa_flags = SA_NOCLDWAIT;
	sigaction(SIGCHLD, &sa, NULL);
}

static void child_write(const char *s)
{
	if (write(2, s, strlen(s)) < 0)
		return;
}

/*
 * The child: only system calls from here to execve(), the other threads of
 * the ikcd do not exist in this process.
 */
static void ikcc_child(const struct dkm_proc_creat *pc, char **argv, char **envp,
		       int go_fd)
{
	struct dkm_distributed di;
	struct dkm_req_argv a;
	struct sigaction sa;
	sigset_t set;
	char go = 0;
	int sig, fd;

	if (read(go_fd, &go, 1) != 1 || go != 1)
		_exit(127);

	for (fd = 0; fd < 1024; fd++)
		close(fd);
	setsid();

	/* the process is to see the name of the node it was started on */
	if (unshare(CLONE_NEWUTS) == 0)
		sethostname(pc->o_node, strlen(pc->o_node));

	umask(pc->umask);
	setpriority(PRIO_PROCESS, 0, pc->nice);

	memset(&sa, 0, sizeof(sa));
	sigemptyset(&set);
	for (sig = 1; sig <= 64; sig++) {
		if (sig == SIGKILL || sig == SIGSTOP)
			continue;
		sa.sa_handler = (pc->sig_ignored >> (sig - 1)) & 1 ? SIG_IGN : SIG_DFL;
		sigaction(sig, &sa, NULL);
		if ((pc->sig_blocked >> (sig - 1)) & 1)
			sigaddset(&set, sig);
	}
	sigprocmask(SIG_SETMASK, &set, NULL);

	/* become a distributed task; this opens the remote files */
	memset(&di, 0, sizeof(di));
	strncpy(di.o_node, pc->o_node, sizeof(di.o_node) - 1);
	di.o_pid = pc->o_pid;
	di.fd_mask = pc->fd_mask;
	memset(&a, 0, sizeof(a));
	a.arg0 = DKM_ARG(&di);
	if (dkmctl(DKM_SET_DISTRIBUTED, 0, 0, &a) < 0)
		_exit(127);

	if (pc->gid || pc->uid) {
		setgroups(0, NULL);
		if (setgid(pc->gid) || setuid(pc->uid))
			_exit(126);
	}

	execve(pc->file_name, argv, envp);

	child_write("dkm: cannot execute ");
	child_write(pc->file_name);
	child_write(" on the remote node: ");
	child_write(strerror(errno));
	child_write("\n");
	_exit(errno == ENOENT ? 127 : 126);
}

/* split a block of count NUL terminated strings into a vector */
static char **ikcc_vector(char **p, char *end, unsigned int count)
{
	char **v = calloc(count + 1, sizeof(char *));
	unsigned int i;

	if (!v)
		return NULL;
	for (i = 0; i < count; i++) {
		char *nul = *p < end ? memchr(*p, 0, end - *p) : NULL;

		if (!nul) {
			free(v);
			return NULL;
		}
		v[i] = *p;
		*p = nul + 1;
	}
	return v;
}

/*
 * Create a process for a remote node. Returns its pid, or a negative errno.
 */
int ikcc_create(struct ikc_request *request)
{
	const struct dkm_proc_creat *pc = &request->u.creat;
	char *p = request->data, *end = request->data + request->data_len;
	char **argv, **envp;
	int fds[2], i, slot = -1;
	pid_t pid;

	if (pc->argc > 4096 || pc->envc > 4096 || !request->data)
		return -EINVAL;
	argv = ikcc_vector(&p, end, pc->argc);
	envp = argv ? ikcc_vector(&p, end, pc->envc) : NULL;
	if (!argv || !envp) {
		free(argv);
		return -EINVAL;
	}
	if (pipe2(fds, O_CLOEXEC) < 0) {
		free(argv);
		free(envp);
		return -errno;
	}

	pthread_mutex_lock(&children_mutex);
	for (i = 0; i < IKCC_MAX_CHILDREN; i++) {
		if (!children[i].r_pid) {
			slot = i;
			break;
		}
	}
	pid = slot < 0 ? -1 : fork();
	if (pid == 0) {
		close(fds[1]);
		ikcc_child(pc, argv, envp, fds[0]);
		_exit(127);
	}
	if (pid > 0) {
		children[slot].r_pid = pid;
		children[slot].o_pid = pc->o_pid;
		strcpy(children[slot].o_node, pc->o_node);
		children[slot].go_fd = fds[1];
		children[slot].created = time(NULL);
	}
	pthread_mutex_unlock(&children_mutex);

	close(fds[0]);
	free(argv);
	free(envp);
	if (pid <= 0) {
		close(fds[1]);
		return slot < 0 ? -EAGAIN : -errno;
	}
	ikc_log_debug("created pid %d for %s:%d (%s)\n", (int)pid, pc->o_node,
		      (int)pc->o_pid, pc->file_name);
	return pid;
}

/* with the mutex held */
static struct ikcc_child *ikcc_find(pid_t r_pid, const char *o_node, pid_t o_pid)
{
	int i;

	for (i = 0; i < IKCC_MAX_CHILDREN; i++)
		if (children[i].r_pid == r_pid && children[i].o_pid == o_pid &&
		    !strcmp(children[i].o_node, o_node))
			return &children[i];
	return NULL;
}

/*
 * Start a prepared process, or drop it. Returns 0 or an errno.
 */
int ikcc_go(pid_t r_pid, const char *o_node, pid_t o_pid, int go)
{
	struct ikcc_child *c;
	char byte = go ? 1 : 0;
	int ret = ESRCH;

	pthread_mutex_lock(&children_mutex);
	c = ikcc_find(r_pid, o_node, o_pid);
	if (c && c->go_fd >= 0) {
		ret = write(c->go_fd, &byte, 1) == 1 ? 0 : EIO;
		close(c->go_fd);
		c->go_fd = -1;
		if (!go)
			memset(c, 0, sizeof(*c));
	} else if (c) {
		ret = 0;	/* started already */
	}
	pthread_mutex_unlock(&children_mutex);
	return ret;
}

/*
 * Deliver a signal that was sent to the shadow task. Only to a process we
 * run for exactly that shadow task.
 */
int ikcc_signal(pid_t r_pid, const char *o_node, pid_t o_pid, int sig)
{
	int ret = ESRCH;

	pthread_mutex_lock(&children_mutex);
	if (ikcc_find(r_pid, o_node, o_pid))
		ret = kill(r_pid, sig) ? errno : 0;
	pthread_mutex_unlock(&children_mutex);
	return ret;
}

/* the kernel has reported the exit of a distributed process */
void ikcc_forget(pid_t r_pid)
{
	int i;

	pthread_mutex_lock(&children_mutex);
	for (i = 0; i < IKCC_MAX_CHILDREN; i++) {
		if (children[i].r_pid == r_pid) {
			if (children[i].go_fd >= 0)
				close(children[i].go_fd);
			memset(&children[i], 0, sizeof(children[i]));
		}
	}
	pthread_mutex_unlock(&children_mutex);
}

/*
 * Prepared processes whose origin node never said go: closing the pipe
 * makes them exit.
 */
void ikcc_reap_stale(void)
{
	time_t now = time(NULL);
	int i;

	pthread_mutex_lock(&children_mutex);
	for (i = 0; i < IKCC_MAX_CHILDREN; i++) {
		if (children[i].r_pid && children[i].go_fd >= 0 &&
		    now - children[i].created > IKC_GO_TIMEOUT) {
			ikc_log_err(IKC_LOG, "pid %d for %s:%d was never started, dropped\n",
				    (int)children[i].r_pid, children[i].o_node,
				    (int)children[i].o_pid);
			close(children[i].go_fd);
			memset(&children[i], 0, sizeof(children[i]));
		}
	}
	pthread_mutex_unlock(&children_mutex);
}
