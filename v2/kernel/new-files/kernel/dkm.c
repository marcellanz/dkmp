// SPDX-License-Identifier: GPL-2.0
/*
 * DKM, Distributed Kernel Multiprocessing
 *
 * Distributes processes to other nodes of a LAN at execve() time. The
 * design is the one of the 1999 diploma thesis by Marcel Lanz (Linux
 * 2.2.13); this file carries it to a current kernel and adds the third
 * stage that the thesis only described.
 *
 * The kernel never talks to the network. A user space daemon, ikcd, does
 * that. The interface between the two ("kii") is the dkmctl() system call
 * plus SIGUSR2: a task that needs something from another node queues a
 * request, the kernel signals ikcd and the task sleeps until ikcd delivers
 * the response with DKM_PUT_RESP.
 *
 *   origin node                            remote node
 *   -----------                            -----------
 *   execve()
 *     DKM_REQ_MAP        -> ikcd -> csd: which node?
 *     DKM_REQ_PROC_CREAT -> ikcd ........> ikcd: fork, DKM_SET_DISTRIBUTED,
 *   task becomes the                             execve() = distributed task
 *   shadow task
 *     DKM_RSYSCALL <.......... ikcd <.... DKM_REQ_SYSCALL (read/write/open ..
 *     runs it on its own fds                  on a "remote file")
 *     DKM_REQ_SYSCALL_RET ---> ikcd ....> DKM_PUT_RESP
 *     signal -> DKM_REQ_SIGNAL -> ikcd ..> kill()
 *     DKM_REMOTE_EXIT <------- ikcd <.... DKM_REQ_EXIT on exit
 *     exits with the same status
 *
 * The shadow task loads no program and uses no CPU. It keeps the pid, the
 * parent, the terminal and the open files of the process, so everything on
 * the origin node that refers to the process keeps working.
 */

#define pr_fmt(fmt) "dkm: " fmt

#include <linux/anon_inodes.h>
#include <linux/atomic.h>
#include <linux/binfmts.h>
#include <linux/capability.h>
#include <linux/cleanup.h>
#include <linux/completion.h>
#include <linux/cred.h>
#include <linux/dkm.h>
#include <linux/fcntl.h>
#include <linux/fdtable.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/init.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/mman.h>
#include <linux/pid.h>
#include <linux/proc_fs.h>
#include <linux/refcount.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/seq_file.h>
#include <linux/signal.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/syscalls.h>
#include <linux/task_work.h>
#include <linux/termios.h>
#include <linux/uaccess.h>
#include <linux/uio.h>
#include <linux/utsname.h>
#include <linux/wait.h>

#define DKM_MAP_TIMEOUT		(2 * HZ)
#define DKM_CREAT_TIMEOUT	(6 * HZ)
#define DKM_SCRATCH_SIZE	(DKM_MAX_IO + PAGE_SIZE)

/* A handler that is neither SIG_DFL nor SIG_IGN; it is never called. */
#define DKM_SIG_CATCH		((__sighandler_t)2)

/*
 * A request from the kernel to ikcd.
 */
struct dkm_request {
	struct list_head	list;		/* on dkm_requests */
	refcount_t		ref;
	u32			id;
	int			req;		/* DKM_REQ_* */
	int			state;		/* DKM_REQ_IN_* */
	pid_t			pid;		/* requesting process */
	bool			async;		/* nobody waits for a response */
	bool			queued;
	struct completion	done;
	int			status;		/* 0 or -errno, set by ikcd */

	void			*hdr;		/* fixed arguments */
	u32			hdr_len;
	void			*data;		/* variable arguments */
	u32			data_len;

	/* response */
	char			r_node[DKM_NODE_LEN];
	pid_t			r_pid;
	s64			ret;
	void			*rdata;
	u32			rdata_len;
	u32			rdata_max;
};

/*
 * What a distributed task, its children and its remote files know about
 * the origin node.
 */
struct dkm_link {
	refcount_t		ref;
	char			o_node[DKM_NODE_LEN];
	pid_t			o_pid;
	pid_t			r_pid;		/* the distributed process itself */
	bool			dead;		/* the shadow task is gone */
	bool			exit_sent;
	struct dkm_request	*exit_req;	/* preallocated */
};

/* An operation waiting to be run by a shadow task. */
struct dkm_op {
	struct list_head	list;
	struct dkm_syscall	sc;
	void			*data;
};

/* task_struct->dkm: only shadow and distributed tasks have one. */
struct dkm_task {
	refcount_t		ref;
	u32			role;
	pid_t			o_pid;
	pid_t			r_pid;
	char			o_node[DKM_NODE_LEN];
	char			r_node[DKM_NODE_LEN];
	char			file_name[DKM_PATH_LEN];

	/* shadow task; protected by dkm_lock */
	struct list_head	shadows;
	struct task_struct	*task;
	wait_queue_head_t	wq;
	struct list_head	inbox;
	bool			committed;	/* exec done, loop may start */
	bool			in_op;
	bool			cancel;
	bool			exit_pending;
	u32			cur_cookie;
	int			exit_status;
	unsigned long		scratch;	/* user mapping for forwarded I/O */
	void			*rbuf;
	struct dkm_request	*kill_req;	/* preallocated */

	/* distributed task */
	struct dkm_link		*link;
};

static DEFINE_SPINLOCK(dkm_lock);
static struct pid *dkm_ikcd_pid;
static LIST_HEAD(dkm_requests);
static LIST_HEAD(dkm_shadows);
static u32 dkm_next_id;

enum {
	DKM_STAT_EXEC_ASKED,		/* execve()s that issued a MAP request */
	DKM_STAT_EXEC_DISTRIBUTED,	/* ... that became a shadow task */
	DKM_STAT_EXEC_FALLBACK,		/* ... that should have, but ran locally */
	DKM_STAT_TASKS_RECEIVED,	/* distributed tasks started here */
	DKM_STAT_OPS_FORWARDED,		/* operations sent to a shadow task */
	DKM_STAT_OPS_SERVED,		/* operations run by shadow tasks here */
	DKM_STAT_SIGNALS_FORWARDED,
	DKM_NR_STATS
};

static atomic_long_t dkm_stats[DKM_NR_STATS];

static inline void dkm_stat(int which)
{
	atomic_long_inc(&dkm_stats[which]);
}

static const char *dkm_this_node(void)
{
	return init_uts_ns.name.nodename;
}

/*
 * Requests
 */

static struct dkm_request *dkm_req_alloc(int type, u32 hdr_len, u32 data_len,
					 bool async)
{
	struct dkm_request *r;

	r = kzalloc(sizeof(*r) + hdr_len, GFP_KERNEL);
	if (!r)
		return NULL;
	if (data_len) {
		r->data = kvmalloc(data_len, GFP_KERNEL);
		if (!r->data) {
			kfree(r);
			return NULL;
		}
	}
	refcount_set(&r->ref, 1);
	INIT_LIST_HEAD(&r->list);
	init_completion(&r->done);
	r->req = type;
	r->async = async;
	r->hdr = r + 1;
	r->hdr_len = hdr_len;
	r->data_len = data_len;
	return r;
}

static void dkm_req_put(struct dkm_request *r)
{
	if (r && refcount_dec_and_test(&r->ref)) {
		kvfree(r->data);
		kvfree(r->rdata);
		kfree(r);
	}
}

static void dkm_ikcd_unreg(struct pid *who);

/* Queue a request and tell ikcd about it. */
static int dkm_req_submit(struct dkm_request *r)
{
	struct pid *ikcd;
	int err;

	spin_lock(&dkm_lock);
	ikcd = dkm_ikcd_pid;
	if (!ikcd) {
		spin_unlock(&dkm_lock);
		return -ENOENT;
	}
	get_pid(ikcd);
	if (!++dkm_next_id)
		dkm_next_id = 1;
	r->id = dkm_next_id;
	r->pid = task_tgid_nr(current);
	if (r->req == DKM_REQ_SYSCALL)
		((struct dkm_syscall *)r->hdr)->cookie = r->id;
	r->state = DKM_REQ_IN_DO_REQ;
	refcount_inc(&r->ref);
	list_add_tail(&r->list, &dkm_requests);
	r->queued = true;
	spin_unlock(&dkm_lock);

	err = kill_pid(ikcd, SIGUSR2, 1);
	if (err == -ESRCH)
		dkm_ikcd_unreg(ikcd);
	put_pid(ikcd);
	return 0;
}

/*
 * DKM_DO_REQ: submit a request and sleep until ikcd has put the response.
 * A timeout of 0 waits forever. Returns 0 or a negative errno; -ERESTARTSYS
 * if a signal ended the wait.
 */
static int dkm_do_req(struct dkm_request *r, long timeout, bool interruptible)
{
	bool mine = false;
	long w;
	int err;

	err = dkm_req_submit(r);
	if (err)
		return err;

	if (!timeout)
		timeout = MAX_SCHEDULE_TIMEOUT;
	if (interruptible)
		w = wait_for_completion_interruptible_timeout(&r->done, timeout);
	else
		w = wait_for_completion_killable_timeout(&r->done, timeout);
	if (w > 0)
		return r->status;

	/* timed out or interrupted: take the request back */
	spin_lock(&dkm_lock);
	if (r->queued) {
		list_del_init(&r->list);
		r->queued = false;
		r->state = DKM_REQ_FINISHED;
		mine = true;
	}
	spin_unlock(&dkm_lock);
	if (!mine)
		return r->status;	/* the response arrived just now */
	dkm_req_put(r);
	return w ? w : -ETIMEDOUT;
}

/* dkm_lock held */
static struct dkm_request *dkm_req_find(u32 id, pid_t pid, int type, int state)
{
	struct dkm_request *r;

	list_for_each_entry(r, &dkm_requests, list) {
		if (r->state != state || r->req != type)
			continue;
		if (id ? r->id == id : r->pid == pid)
			return r;
	}
	return NULL;
}

/* dkm_lock held; the caller drops the list's reference */
static void dkm_req_finish(struct dkm_request *r, int status)
{
	list_del_init(&r->list);
	r->queued = false;
	r->state = DKM_REQ_FINISHED;
	r->status = status;
	complete(&r->done);
}

/*
 * ikcd side of the kii
 */

bool dkm_ikcd_is(struct task_struct *tsk)
{
	struct pid *ikcd = READ_ONCE(dkm_ikcd_pid);

	return ikcd && task_tgid(tsk) == ikcd;
}

static int dkm_ikcd_reg(void)
{
	struct pid *pid = get_pid(task_tgid(current));

	spin_lock(&dkm_lock);
	if (dkm_ikcd_pid) {
		spin_unlock(&dkm_lock);
		put_pid(pid);
		return -EBUSY;
	}
	dkm_ikcd_pid = pid;
	spin_unlock(&dkm_lock);
	pr_info("ikcd registered, pid %d\n", task_tgid_nr(current));
	return 0;
}

/* Unregister ikcd and fail everything that waits for it. */
static void dkm_ikcd_unreg(struct pid *who)
{
	struct dkm_request *r, *n;
	LIST_HEAD(gone);

	spin_lock(&dkm_lock);
	if (!dkm_ikcd_pid || (who && dkm_ikcd_pid != who)) {
		spin_unlock(&dkm_lock);
		return;
	}
	who = dkm_ikcd_pid;
	dkm_ikcd_pid = NULL;
	list_for_each_entry_safe(r, n, &dkm_requests, list) {
		dkm_req_finish(r, -EIO);
		list_add(&r->list, &gone);
	}
	spin_unlock(&dkm_lock);

	list_for_each_entry_safe(r, n, &gone, list) {
		list_del_init(&r->list);
		dkm_req_put(r);
	}
	put_pid(who);
	pr_info("ikcd unregistered\n");
}

static int dkm_get_req(struct dkm_req_argv *a)
{
	struct dkm_request *r;
	s32 pid = -1, type = -1;
	u32 id = 0, data_len = 0;
	bool found = false;

	spin_lock(&dkm_lock);
	list_for_each_entry(r, &dkm_requests, list) {
		if (r->state != DKM_REQ_IN_DO_REQ)
			continue;
		r->state = DKM_REQ_IN_GET_REQ;
		pid = r->pid;
		type = r->req;
		id = r->id;
		data_len = r->data_len;
		found = true;
		break;
	}
	spin_unlock(&dkm_lock);

	if (put_user(pid, (s32 __user *)u64_to_user_ptr(a->arg0)) ||
	    put_user(type, (s32 __user *)u64_to_user_ptr(a->arg1)) ||
	    (a->arg2 && put_user(id, (u32 __user *)u64_to_user_ptr(a->arg2))) ||
	    (a->arg3 && put_user(data_len, (u32 __user *)u64_to_user_ptr(a->arg3)))) {
		if (found) {
			spin_lock(&dkm_lock);
			r = dkm_req_find(id, 0, type, DKM_REQ_IN_GET_REQ);
			if (r)
				r->state = DKM_REQ_IN_DO_REQ;
			spin_unlock(&dkm_lock);
		}
		return -EFAULT;
	}
	return found ? 0 : 1;	/* 1: nothing pending, as in 1999 */
}

static int dkm_get_args(pid_t pid, int type, struct dkm_req_argv *a)
{
	struct dkm_request *r;
	bool async;
	int err = 0;

	spin_lock(&dkm_lock);
	r = dkm_req_find((u32)a->arg5, pid, type, DKM_REQ_IN_GET_REQ);
	if (!r) {
		spin_unlock(&dkm_lock);
		return -ESRCH;
	}
	refcount_inc(&r->ref);
	r->state = DKM_REQ_IN_GET_ARGS;
	async = r->async;
	if (async) {
		list_del_init(&r->list);
		r->queued = false;
	}
	spin_unlock(&dkm_lock);

	if (r->hdr_len &&
	    copy_to_user(u64_to_user_ptr(a->arg0), r->hdr, r->hdr_len))
		err = -EFAULT;
	if (!err && r->data_len) {
		if (a->arg2 < r->data_len)
			err = -EMSGSIZE;
		else if (copy_to_user(u64_to_user_ptr(a->arg1), r->data,
				      r->data_len))
			err = -EFAULT;
	}

	if (async) {
		dkm_req_put(r);		/* the list's reference */
	} else if (err) {
		/* ikcd cannot process it; do not leave the task hanging */
		bool mine = false;

		spin_lock(&dkm_lock);
		if (r->queued) {
			dkm_req_finish(r, -EIO);
			mine = true;
		}
		spin_unlock(&dkm_lock);
		if (mine)
			dkm_req_put(r);
	}
	dkm_req_put(r);
	return err;
}

static int dkm_put_resp(pid_t pid, int type, struct dkm_req_argv *a)
{
	struct dkm_request *r;
	struct dkm_sysret sr = {};
	char node[DKM_NODE_LEN] = "";
	int status = (int)a->arg3;
	void *data = NULL;
	s32 r_pid = 0;
	long n;

	if (status > 0)
		status = -status;

	switch (type) {
	case DKM_REQ_MAP:
		if (status)
			break;
		n = strncpy_from_user(node, u64_to_user_ptr(a->arg0), sizeof(node));
		if (n < 0)
			return -EFAULT;
		if (n >= sizeof(node))
			return -ENAMETOOLONG;
		break;
	case DKM_REQ_PROC_CREAT:
		if (status)
			break;
		if (get_user(r_pid, (s32 __user *)u64_to_user_ptr(a->arg0)))
			return -EFAULT;
		break;
	case DKM_REQ_SYSCALL:
		if (status)
			break;
		if (copy_from_user(&sr, u64_to_user_ptr(a->arg0), sizeof(sr)))
			return -EFAULT;
		if (sr.data_len > DKM_MAX_IO || sr.data_len > a->arg2)
			return -EINVAL;
		if (sr.data_len) {
			data = vmemdup_user(u64_to_user_ptr(a->arg1), sr.data_len);
			if (IS_ERR(data))
				return PTR_ERR(data);
		}
		break;
	default:
		return -EINVAL;
	}

	spin_lock(&dkm_lock);
	r = dkm_req_find((u32)a->arg5, pid, type, DKM_REQ_IN_GET_ARGS);
	if (!r) {
		spin_unlock(&dkm_lock);
		kvfree(data);
		return -ESRCH;
	}
	r->state = DKM_REQ_IN_PUT_RESP;
	strscpy(r->r_node, node, sizeof(r->r_node));
	r->r_pid = r_pid;
	r->ret = (s64)sr.ret;
	if (data && sr.data_len <= r->rdata_max) {
		memcpy(r->rdata, data, sr.data_len);
		r->rdata_len = sr.data_len;
	}
	dkm_req_finish(r, status);
	spin_unlock(&dkm_lock);

	dkm_req_put(r);
	kvfree(data);
	return 0;
}

/*
 * Task state
 */

static void dkm_link_put(struct dkm_link *link)
{
	if (link && refcount_dec_and_test(&link->ref)) {
		dkm_req_put(link->exit_req);
		kfree(link);
	}
}

static struct dkm_task *dkm_task_alloc(u32 role)
{
	struct dkm_task *d = kzalloc_obj(*d);

	if (!d)
		return NULL;
	refcount_set(&d->ref, 1);
	d->role = role;
	INIT_LIST_HEAD(&d->shadows);
	INIT_LIST_HEAD(&d->inbox);
	init_waitqueue_head(&d->wq);
	return d;
}

static void dkm_op_free(struct dkm_op *op)
{
	kvfree(op->data);
	kfree(op);
}

static void dkm_task_put(struct dkm_task *d)
{
	struct dkm_op *op, *n;

	if (!d || !refcount_dec_and_test(&d->ref))
		return;
	list_for_each_entry_safe(op, n, &d->inbox, list)
		dkm_op_free(op);
	dkm_req_put(d->kill_req);
	dkm_link_put(d->link);
	kvfree(d->rbuf);
	kfree(d);
}

static struct dkm_task *dkm_task_get(struct task_struct *tsk)
{
	struct dkm_task *d;

	task_lock(tsk);
	d = tsk->dkm;
	if (d)
		refcount_inc(&d->ref);
	task_unlock(tsk);
	return d;
}

static void dkm_task_set(struct task_struct *tsk, struct dkm_task *d)
{
	task_lock(tsk);
	tsk->dkm = d;
	task_unlock(tsk);
}

/* fork(): the children of a distributed task share its link to the origin */
void dkm_fork(struct task_struct *child, struct task_struct *parent)
{
	struct dkm_task *pd = parent->dkm, *d;

	child->dkm = NULL;
	if (likely(!pd) || pd->role != DKM_ROLE_DISTRIBUTED)
		return;
	d = dkm_task_alloc(DKM_ROLE_DISTRIBUTED);
	if (!d)
		return;
	d->o_pid = pd->o_pid;
	d->r_pid = pd->r_pid;
	memcpy(d->o_node, pd->o_node, sizeof(d->o_node));
	memcpy(d->r_node, pd->r_node, sizeof(d->r_node));
	memcpy(d->file_name, pd->file_name, sizeof(d->file_name));
	refcount_inc(&pd->link->ref);
	d->link = pd->link;
	child->dkm = d;
}

/* A task that never ran (failed fork) */
void dkm_free_task(struct task_struct *tsk)
{
	dkm_task_put(tsk->dkm);
	tsk->dkm = NULL;
}

/* dkm_lock held */
static struct dkm_task *dkm_shadow_find(pid_t o_pid)
{
	struct dkm_task *sh;

	list_for_each_entry(sh, &dkm_shadows, shadows)
		if (sh->o_pid == o_pid)
			return sh;
	return NULL;
}

/* Send an asynchronous request; consumes the caller's reference. */
static void dkm_req_send(struct dkm_request *r)
{
	if (r) {
		dkm_req_submit(r);
		dkm_req_put(r);
	}
}

static struct dkm_request *dkm_signal_req(const struct dkm_task *sh, int sig)
{
	struct dkm_request *r;
	struct dkm_signal *s;

	r = dkm_req_alloc(DKM_REQ_SIGNAL, sizeof(*s), 0, true);
	if (!r)
		return NULL;
	s = r->hdr;
	strscpy(s->node, sh->r_node, sizeof(s->node));
	s->pid = sh->r_pid;
	s->o_pid = sh->o_pid;
	s->sig = sig;
	return r;
}

void __dkm_exit_task(struct task_struct *tsk, int group_dead)
{
	struct dkm_request *r = NULL;
	struct dkm_task *d = tsk->dkm;
	struct dkm_link *link;

	if (group_dead && dkm_ikcd_is(tsk))
		dkm_ikcd_unreg(task_tgid(tsk));
	if (!d)
		return;
	dkm_task_set(tsk, NULL);

	switch (d->role) {
	case DKM_ROLE_SHADOW:
		spin_lock(&dkm_lock);
		list_del_init(&d->shadows);
		d->task = NULL;
		/* not ended by the distributed task: take it down as well */
		if (!d->exit_pending && d->r_pid > 0) {
			r = d->kill_req;
			d->kill_req = NULL;
		}
		spin_unlock(&dkm_lock);
		if (r) {
			((struct dkm_signal *)r->hdr)->pid = d->r_pid;
			dkm_req_send(r);
		}
		break;
	case DKM_ROLE_DISTRIBUTED:
		link = d->link;
		if (!group_dead || task_tgid_nr(tsk) != link->r_pid)
			break;
		spin_lock(&dkm_lock);
		if (!link->exit_sent) {
			link->exit_sent = true;
			r = link->exit_req;
			link->exit_req = NULL;
		}
		spin_unlock(&dkm_lock);
		if (r) {
			struct signal_struct *sig = tsk->signal;

			((struct dkm_exit *)r->hdr)->status =
				(sig->flags & SIGNAL_GROUP_EXIT) ?
				sig->group_exit_code : tsk->exit_code;
			dkm_req_send(r);
		}
		break;
	}
	dkm_task_put(d);
}

/*
 * Distributed task side: operations forwarded to the shadow task
 */

static void dkm_cancel_remote(struct dkm_link *link, u32 cookie)
{
	struct dkm_request *r;
	struct dkm_cancel *c;

	r = dkm_req_alloc(DKM_REQ_CANCEL, sizeof(*c), 0, true);
	if (!r)
		return;
	c = r->hdr;
	strscpy(c->node, link->o_node, sizeof(c->node));
	c->pid = link->o_pid;
	c->cookie = cookie;
	dkm_req_send(r);
}

/*
 * Have the shadow task perform one operation. Returns its result, or a
 * negative errno if it could not be delivered.
 */
static s64 dkm_rsys(struct dkm_link *link, u32 op, int fd, u32 flags, u32 mode,
		    u64 arg, const void *wdata, u32 wlen,
		    void *rdata, u32 rmax, u32 *rlen, bool noreply)
{
	struct dkm_request *r;
	struct dkm_syscall *sc;
	s64 ret;
	int err;

	if (READ_ONCE(link->dead))
		return -EIO;

	r = dkm_req_alloc(DKM_REQ_SYSCALL, sizeof(*sc), wlen, noreply);
	if (!r)
		return -ENOMEM;
	sc = r->hdr;
	strscpy(sc->node, link->o_node, sizeof(sc->node));
	sc->pid = link->o_pid;
	sc->r_pid = link->r_pid;
	sc->op = op;
	sc->fd = fd;
	sc->flags = flags;
	sc->mode = mode;
	sc->arg = arg;
	sc->data_len = wlen;
	sc->noreply = noreply;
	if (wlen)
		memcpy(r->data, wdata, wlen);
	if (rmax) {
		r->rdata = kvmalloc(rmax, GFP_KERNEL);
		if (!r->rdata) {
			dkm_req_put(r);
			return -ENOMEM;
		}
		r->rdata_max = rmax;
	}
	dkm_stat(DKM_STAT_OPS_FORWARDED);

	if (noreply) {
		dkm_req_send(r);
		return 0;
	}

	err = dkm_do_req(r, 0, true);
	if (err == -ERESTARTSYS) {
		dkm_cancel_remote(link, r->id);
		ret = -ERESTARTSYS;
	} else if (err) {
		if (err == -ESRCH)
			WRITE_ONCE(link->dead, true);
		ret = -EIO;
	} else {
		ret = r->ret;
		if (rlen) {
			*rlen = min(r->rdata_len, rmax);
			memcpy(rdata, r->rdata, *rlen);
		}
	}
	dkm_req_put(r);
	return ret;
}

/*
 * Remote files: what a distributed task holds in place of the files that
 * are open in its shadow task.
 */

struct dkm_rfile {
	struct dkm_link	*link;
	int		o_fd;
};

static ssize_t dkm_rfile_read_iter(struct kiocb *iocb, struct iov_iter *to)
{
	struct dkm_rfile *rf = iocb->ki_filp->private_data;
	size_t count = min_t(size_t, iov_iter_count(to), DKM_MAX_IO);
	u32 got = 0;
	void *buf;
	s64 ret;

	if (!count)
		return 0;
	buf = kvmalloc(count, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	ret = dkm_rsys(rf->link, DKM_OP_READ, rf->o_fd, 0, 0, count, NULL, 0,
		       buf, count, &got, false);
	if (ret > 0) {
		if (got > ret)
			got = ret;
		ret = copy_to_iter(buf, got, to) == got ? got : -EFAULT;
	}
	kvfree(buf);
	return ret;
}

static ssize_t dkm_rfile_write_iter(struct kiocb *iocb, struct iov_iter *from)
{
	struct dkm_rfile *rf = iocb->ki_filp->private_data;
	ssize_t total = 0;
	void *buf;
	s64 ret = 0;

	buf = kvmalloc(DKM_MAX_IO, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	while (iov_iter_count(from)) {
		size_t n = min_t(size_t, iov_iter_count(from), DKM_MAX_IO);

		if (copy_from_iter(buf, n, from) != n) {
			ret = -EFAULT;
			break;
		}
		ret = dkm_rsys(rf->link, DKM_OP_WRITE, rf->o_fd, 0, 0, 0,
			       buf, n, NULL, 0, NULL, false);
		if (ret <= 0)
			break;
		total += ret;
		if (ret < n)
			break;
	}
	kvfree(buf);
	return total ? total : ret;
}

static loff_t dkm_rfile_llseek(struct file *file, loff_t offset, int whence)
{
	struct dkm_rfile *rf = file->private_data;

	return dkm_rsys(rf->link, DKM_OP_LSEEK, rf->o_fd, whence, 0, offset,
			NULL, 0, NULL, 0, NULL, false);
}

#define DKM_IOC_IN	1	/* data goes to the origin node */
#define DKM_IOC_OUT	2	/* data comes back */

/* The ioctls that are forwarded; everything else is -ENOTTY. */
static const struct dkm_ioctl {
	unsigned int	cmd;
	u16		size;
	u8		dir;
} dkm_ioctls[] = {
	{ TCGETS,	sizeof(struct termios),		DKM_IOC_OUT },
	{ TCSETS,	sizeof(struct termios),		DKM_IOC_IN },
	{ TCSETSW,	sizeof(struct termios),		DKM_IOC_IN },
	{ TCSETSF,	sizeof(struct termios),		DKM_IOC_IN },
	{ TCGETS2,	sizeof(struct termios2),	DKM_IOC_OUT },
	{ TCSETS2,	sizeof(struct termios2),	DKM_IOC_IN },
	{ TCSETSW2,	sizeof(struct termios2),	DKM_IOC_IN },
	{ TCSETSF2,	sizeof(struct termios2),	DKM_IOC_IN },
	{ TIOCGWINSZ,	sizeof(struct winsize),		DKM_IOC_OUT },
	{ TIOCSWINSZ,	sizeof(struct winsize),		DKM_IOC_IN },
	{ TIOCGPGRP,	sizeof(pid_t),			DKM_IOC_OUT },
	{ FIONREAD,	sizeof(int),			DKM_IOC_OUT },
	{ TIOCOUTQ,	sizeof(int),			DKM_IOC_OUT },
	{ TCFLSH,	0,				0 },
	{ TCSBRK,	0,				0 },
	{ TCXONC,	0,				0 },
};

static const struct dkm_ioctl *dkm_ioctl_lookup(unsigned int cmd)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(dkm_ioctls); i++)
		if (dkm_ioctls[i].cmd == cmd)
			return &dkm_ioctls[i];
	return NULL;
}

static long dkm_rfile_ioctl(struct file *file, unsigned int cmd,
			    unsigned long arg)
{
	struct dkm_rfile *rf = file->private_data;
	const struct dkm_ioctl *ioc = dkm_ioctl_lookup(cmd);
	void __user *argp = (void __user *)arg;
	char buf[64];
	u32 got = 0;
	s64 ret;

	if (!ioc)
		return -ENOTTY;
	BUILD_BUG_ON(sizeof(struct termios2) > sizeof(buf));
	if ((ioc->dir & DKM_IOC_IN) && copy_from_user(buf, argp, ioc->size))
		return -EFAULT;
	ret = dkm_rsys(rf->link, DKM_OP_IOCTL, rf->o_fd, cmd, 0,
		       ioc->size ? 0 : arg,
		       buf, (ioc->dir & DKM_IOC_IN) ? ioc->size : 0,
		       buf, (ioc->dir & DKM_IOC_OUT) ? ioc->size : 0, &got,
		       false);
	if (ret >= 0 && (ioc->dir & DKM_IOC_OUT)) {
		if (got != ioc->size || copy_to_user(argp, buf, ioc->size))
			return -EFAULT;
	}
	return ret;
}

static int dkm_rfile_release(struct inode *inode, struct file *file)
{
	struct dkm_rfile *rf = file->private_data;

	/* Must not block. A dying process is cleaned up by its exit report. */
	if (!READ_ONCE(rf->link->exit_sent))
		dkm_rsys(rf->link, DKM_OP_CLOSE, rf->o_fd, 0, 0, 0,
			 NULL, 0, NULL, 0, NULL, true);
	dkm_link_put(rf->link);
	kfree(rf);
	return 0;
}

static const struct file_operations dkm_rfile_fops = {
	.owner		= THIS_MODULE,
	.read_iter	= dkm_rfile_read_iter,
	.write_iter	= dkm_rfile_write_iter,
	.llseek		= dkm_rfile_llseek,
	.unlocked_ioctl	= dkm_rfile_ioctl,
	.release	= dkm_rfile_release,
	.splice_read	= copy_splice_read,
	.splice_write	= iter_file_splice_write,
};

static struct file *dkm_rfile_create(struct dkm_link *link, int o_fd, int flags)
{
	struct dkm_rfile *rf;
	struct file *file;

	rf = kzalloc_obj(*rf);
	if (!rf)
		return ERR_PTR(-ENOMEM);
	refcount_inc(&link->ref);
	rf->link = link;
	rf->o_fd = o_fd;
	file = anon_inode_getfile("[dkm]", &dkm_rfile_fops, rf,
				  flags & (O_ACCMODE | O_APPEND | O_NONBLOCK));
	if (IS_ERR(file)) {
		dkm_link_put(link);
		kfree(rf);
	}
	return file;
}

/* Paths a distributed task opens on the node it runs on. */
static const char * const dkm_local_paths[] = {
	"/proc/", "/sys/", "/lib/", "/lib64/", "/usr/lib/",
	"/dev/null", "/dev/zero", "/dev/full", "/dev/random", "/dev/urandom",
	"/etc/ld.so.cache", "/etc/ld.so.preload",
};

static bool dkm_path_is_local(const char *path)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(dkm_local_paths); i++) {
		const char *p = dkm_local_paths[i];
		size_t n = strlen(p);

		if (p[n - 1] == '/' ? !strncmp(path, p, n) : !strcmp(path, p))
			return true;
	}
	return false;
}

/*
 * open() in a distributed task: the file is opened by the shadow task on
 * the origin node, the distributed task gets a remote file for it. Returns
 * false if the file is to be opened locally; otherwise *res is the new file
 * descriptor or a negative errno.
 */
bool __dkm_open(int dfd, struct filename *name, struct open_how *how, int *res)
{
	struct dkm_task *d = current->dkm;
	const char *path = name->name;
	struct dkm_link *link;
	struct file *file;
	s64 ret;
	int fd;

	if (d->role != DKM_ROLE_DISTRIBUTED)
		return false;
	link = d->link;
	if (READ_ONCE(link->dead) || how->resolve ||
	    (how->flags & (O_DIRECTORY | O_PATH | __O_TMPFILE)) ||
	    (path[0] != '/' && dfd != AT_FDCWD) ||
	    dkm_path_is_local(path))
		return false;

	ret = dkm_rsys(link, DKM_OP_OPEN, -1, how->flags, how->mode, 0,
		       path, strlen(path), NULL, 0, NULL, false);
	if (ret < 0) {
		*res = ret;
		return true;
	}

	file = dkm_rfile_create(link, ret, how->flags);
	if (IS_ERR(file)) {
		dkm_rsys(link, DKM_OP_CLOSE, ret, 0, 0, 0, NULL, 0, NULL, 0,
			 NULL, true);
		*res = PTR_ERR(file);
		return true;
	}
	fd = get_unused_fd_flags(how->flags & O_CLOEXEC);
	if (fd < 0)
		fput(file);
	else
		fd_install(fd, file);
	*res = fd;
	return true;
}

static int dkm_set_distributed(struct dkm_req_argv *a)
{
	struct dkm_distributed di;
	struct dkm_request *r;
	struct dkm_exit *ex;
	struct dkm_link *link;
	struct dkm_task *d;
	unsigned int fd;
	int err;

	if (copy_from_user(&di, u64_to_user_ptr(a->arg0), sizeof(di)))
		return -EFAULT;
	if (strnlen(di.o_node, sizeof(di.o_node)) == sizeof(di.o_node))
		return -EINVAL;
	if (current->dkm || !thread_group_empty(current))
		return -EBUSY;

	link = kzalloc_obj(*link);
	d = dkm_task_alloc(DKM_ROLE_DISTRIBUTED);
	r = dkm_req_alloc(DKM_REQ_EXIT, sizeof(*ex), 0, true);
	if (!link || !d || !r) {
		kfree(link);
		dkm_task_put(d);
		dkm_req_put(r);
		return -ENOMEM;
	}

	refcount_set(&link->ref, 1);
	strscpy(link->o_node, di.o_node, sizeof(link->o_node));
	link->o_pid = di.o_pid;
	link->r_pid = task_tgid_nr(current);
	ex = r->hdr;
	strscpy(ex->node, di.o_node, sizeof(ex->node));
	ex->pid = di.o_pid;
	ex->r_pid = link->r_pid;
	link->exit_req = r;
	r = NULL;

	d->link = link;
	d->o_pid = di.o_pid;
	d->r_pid = link->r_pid;
	strscpy(d->o_node, di.o_node, sizeof(d->o_node));
	strscpy(d->r_node, dkm_this_node(), sizeof(d->r_node));

	for (fd = 0; fd < 32; fd++) {
		struct file *file;

		if (!(di.fd_mask & (1u << fd)))
			continue;
		file = dkm_rfile_create(link, fd, O_RDWR);
		if (IS_ERR(file)) {
			err = PTR_ERR(file);
			goto fail;
		}
		err = replace_fd(fd, file, 0);
		fput(file);
		if (err < 0)
			goto fail;
	}

	dkm_task_set(current, d);
	dkm_stat(DKM_STAT_TASKS_RECEIVED);
	return 0;

fail:
	dkm_task_put(d);	/* drops the link as well */
	return err;
}

/*
 * Shadow task
 */

static bool dkm_is_restart(s64 ret)
{
	return ret == -ERESTARTSYS || ret == -ERESTARTNOINTR ||
	       ret == -ERESTARTNOHAND || ret == -ERESTART_RESTARTBLOCK ||
	       ret == -EINTR;
}

static s64 dkm_shadow_lseek(const struct dkm_syscall *sc)
{
	CLASS(fd_pos, f)(sc->fd);

	if (fd_empty(f))
		return -EBADF;
	if (sc->flags > SEEK_MAX)
		return -EINVAL;
	return vfs_llseek(fd_file(f), (loff_t)sc->arg, sc->flags);
}

static s64 dkm_shadow_ioctl(struct dkm_task *sh, const struct dkm_op *op,
			    u32 *rlen)
{
	const struct dkm_syscall *sc = &op->sc;
	const struct dkm_ioctl *ioc = dkm_ioctl_lookup(sc->flags);
	void __user *u = (void __user *)sh->scratch;
	unsigned long arg = sc->arg;
	long ret;

	CLASS(fd, f)(sc->fd);

	if (!ioc)
		return -ENOTTY;
	if (fd_empty(f))
		return -EBADF;
	if (!fd_file(f)->f_op->unlocked_ioctl)
		return -ENOTTY;
	if (ioc->size) {
		arg = sh->scratch;
		if (ioc->dir & DKM_IOC_IN) {
			if (sc->data_len != ioc->size)
				return -EINVAL;
			if (copy_to_user(u, op->data, ioc->size))
				return -EFAULT;
		}
	}
	ret = fd_file(f)->f_op->unlocked_ioctl(fd_file(f), sc->flags, arg);
	if (ret == -ENOIOCTLCMD)
		ret = -ENOTTY;
	if (ret >= 0 && (ioc->dir & DKM_IOC_OUT)) {
		if (copy_from_user(sh->rbuf, u, ioc->size))
			return -EFAULT;
		*rlen = ioc->size;
	}
	return ret;
}

/* Run one forwarded operation on the shadow task's own files. */
static s64 dkm_shadow_exec(struct dkm_task *sh, const struct dkm_op *op,
			   u32 *rlen)
{
	const struct dkm_syscall *sc = &op->sc;
	char __user *u = (char __user *)sh->scratch;
	s64 ret;

	*rlen = 0;
	switch (sc->op) {
	case DKM_OP_READ:
		ret = ksys_read(sc->fd, u, min_t(u64, sc->arg, DKM_MAX_IO));
		if (ret > 0) {
			if (copy_from_user(sh->rbuf, u, ret))
				return -EFAULT;
			*rlen = ret;
		}
		return ret;
	case DKM_OP_WRITE:
		if (copy_to_user(u, op->data, sc->data_len))
			return -EFAULT;
		return ksys_write(sc->fd, u, sc->data_len);
	case DKM_OP_OPEN:
		if (!sc->data_len)
			return -ENOENT;
		if (copy_to_user(u, op->data, sc->data_len) ||
		    put_user(0, u + sc->data_len))
			return -EFAULT;
		return do_sys_open(AT_FDCWD, u, sc->flags & ~O_CLOEXEC, sc->mode);
	case DKM_OP_CLOSE:
		return close_fd(sc->fd);
	case DKM_OP_LSEEK:
		return dkm_shadow_lseek(sc);
	case DKM_OP_IOCTL:
		return dkm_shadow_ioctl(sh, op, rlen);
	}
	return -EINVAL;
}

/* Pass every pending signal on to the distributed task. */
static void dkm_shadow_signals(struct dkm_task *sh)
{
	kernel_siginfo_t info;
	enum pid_type type;
	sigset_t keep;
	int sig;

	clear_notify_signal();
	for (;;) {
		/* everything but SIGKILL, which ends the shadow task itself */
		siginitset(&keep, sigmask(SIGKILL));
		spin_lock_irq(&current->sighand->siglock);
		sig = dequeue_signal(&keep, &info, &type);
		spin_unlock_irq(&current->sighand->siglock);
		if (!sig)
			break;
		dkm_req_send(dkm_signal_req(sh, sig));
		dkm_stat(DKM_STAT_SIGNALS_FORWARDED);
	}
}

static void dkm_shadow_reply(struct dkm_task *sh, const struct dkm_op *op,
			     s64 ret, u32 rlen)
{
	struct dkm_request *r;
	struct dkm_sysret *sr;

	r = dkm_req_alloc(DKM_REQ_SYSCALL_RET, sizeof(*sr), rlen, true);
	if (!r)
		return;
	sr = r->hdr;
	strscpy(sr->node, sh->r_node, sizeof(sr->node));
	sr->pid = op->sc.r_pid;
	sr->cookie = op->sc.cookie;
	sr->ret = ret;
	sr->data_len = rlen;
	if (rlen)
		memcpy(r->data, sh->rbuf, rlen);
	dkm_req_send(r);
}

static void dkm_shadow_do_op(struct dkm_task *sh, struct dkm_op *op)
{
	bool reply = !op->sc.noreply;
	u32 rlen = 0;
	s64 ret;

	for (;;) {
		bool stop;

		ret = dkm_shadow_exec(sh, op, &rlen);
		if (!dkm_is_restart(ret) || !signal_pending(current))
			break;
		/*
		 * Interrupted. If the distributed task gave up on the
		 * operation or is gone, so do we. Otherwise it was a signal
		 * for the process: pass it on and carry on; the distributed
		 * task cancels the operation if the signal interrupts it.
		 */
		spin_lock(&dkm_lock);
		stop = sh->cancel || sh->exit_pending;
		spin_unlock(&dkm_lock);
		if (stop || fatal_signal_pending(current)) {
			reply = false;
			break;
		}
		dkm_shadow_signals(sh);
		if (task_work_pending(current))
			task_work_run();
	}

	spin_lock(&dkm_lock);
	sh->in_op = false;
	spin_unlock(&dkm_lock);

	dkm_stat(DKM_STAT_OPS_SERVED);
	if (reply)
		dkm_shadow_reply(sh, op, ret, rlen);
	dkm_op_free(op);
}

/*
 * The life of a shadow task. Runs at the end of the execve() that turned
 * the task into one. Leaves only through do_group_exit(), or by returning
 * with a fatal signal pending.
 */
static void dkm_shadow_run(struct dkm_task *sh)
{
	sh->rbuf = kvmalloc(DKM_MAX_IO, GFP_KERNEL);
	sh->scratch = vm_mmap(NULL, 0, DKM_SCRATCH_SIZE, PROT_READ | PROT_WRITE,
			      MAP_PRIVATE | MAP_ANONYMOUS, 0);
	if (!sh->rbuf || IS_ERR_VALUE(sh->scratch))
		do_group_exit(SIGKILL);

	for (;;) {
		struct dkm_op *op;
		int status = 0;
		bool exiting;

		/* we never return to user mode, so nobody else runs these */
		if (task_work_pending(current))
			task_work_run();

		spin_lock(&dkm_lock);
		exiting = sh->exit_pending;
		status = sh->exit_status;
		op = list_first_entry_or_null(&sh->inbox, struct dkm_op, list);
		if (op && !exiting) {
			list_del(&op->list);
			sh->in_op = true;
			sh->cancel = false;
			sh->cur_cookie = op->sc.cookie;
		}
		spin_unlock(&dkm_lock);

		if (exiting)
			do_group_exit(status);
		if (fatal_signal_pending(current)) {
			if (op)
				dkm_op_free(op);
			return;
		}
		if (signal_pending(current))
			dkm_shadow_signals(sh);
		if (op) {
			dkm_shadow_do_op(sh, op);
			continue;
		}
		wait_event_interruptible(sh->wq, READ_ONCE(sh->exit_pending) ||
					 !list_empty(&sh->inbox));
	}
}

void __dkm_execve_done(void)
{
	struct dkm_task *sh = current->dkm;

	if (sh->role != DKM_ROLE_SHADOW || !sh->committed)
		return;
	dkm_shadow_run(sh);
	/* a fatal signal is pending; the return to user mode delivers it */
	if (!fatal_signal_pending(current))
		do_group_exit(SIGKILL);
}

/* ikcd: queue an operation for a shadow task */
static int dkm_rsyscall(pid_t o_pid, struct dkm_req_argv *a)
{
	struct dkm_task *sh;
	struct dkm_op *op;
	int err = -ESRCH;

	op = kzalloc_obj(*op);
	if (!op)
		return -ENOMEM;
	if (copy_from_user(&op->sc, u64_to_user_ptr(a->arg0), sizeof(op->sc))) {
		kfree(op);
		return -EFAULT;
	}
	if (op->sc.data_len > DKM_MAX_IO || op->sc.data_len > a->arg2) {
		kfree(op);
		return -EINVAL;
	}
	if (op->sc.data_len) {
		op->data = vmemdup_user(u64_to_user_ptr(a->arg1), op->sc.data_len);
		if (IS_ERR(op->data)) {
			err = PTR_ERR(op->data);
			kfree(op);
			return err;
		}
	}

	spin_lock(&dkm_lock);
	sh = dkm_shadow_find(o_pid);
	if (sh && !sh->exit_pending) {
		list_add_tail(&op->list, &sh->inbox);
		wake_up(&sh->wq);
		err = 0;
	}
	spin_unlock(&dkm_lock);

	if (err)
		dkm_op_free(op);
	return err;
}

/* ikcd: the distributed task has exited with this wait status */
static int dkm_remote_exit(pid_t o_pid, int status)
{
	struct dkm_task *sh;
	int err = -ESRCH;

	spin_lock(&dkm_lock);
	sh = dkm_shadow_find(o_pid);
	if (sh && !sh->exit_pending) {
		sh->exit_pending = true;
		sh->exit_status = status;
		wake_up(&sh->wq);
		if (sh->in_op && sh->task)
			set_notify_signal(sh->task);
		err = 0;
	}
	spin_unlock(&dkm_lock);
	return err;
}

/* ikcd: the distributed task no longer waits for this operation */
static int dkm_cancel(pid_t o_pid, u32 cookie)
{
	struct dkm_op *op, *victim = NULL;
	struct dkm_task *sh;
	int err = -ESRCH;

	spin_lock(&dkm_lock);
	sh = dkm_shadow_find(o_pid);
	if (sh) {
		err = 0;
		if (sh->in_op && sh->cur_cookie == cookie) {
			sh->cancel = true;
			if (sh->task)
				set_notify_signal(sh->task);
		} else {
			list_for_each_entry(op, &sh->inbox, list) {
				if (op->sc.cookie == cookie) {
					list_del(&op->list);
					victim = op;
					break;
				}
			}
		}
	}
	spin_unlock(&dkm_lock);
	if (victim)
		dkm_op_free(victim);
	return err;
}

/*
 * execve()
 */

static u32 dkm_fd_mask(void)
{
	struct files_struct *files = current->files;
	struct fdtable *fdt;
	unsigned int fd;
	u32 mask = 0;

	spin_lock(&files->file_lock);
	fdt = files_fdtable(files);
	for (fd = 0; fd < 32 && fd < fdt->max_fds; fd++) {
		if (rcu_access_pointer(fdt->fd[fd]) && !close_on_exec(fd, files))
			mask |= 1u << fd;
	}
	spin_unlock(&files->file_lock);
	return mask;
}

static u64 dkm_sigset_to_u64(sigset_t *set)
{
	u64 v = 0;
	int sig;

	for (sig = 1; sig <= 64 && sig <= _NSIG; sig++)
		if (sigismember(set, sig))
			v |= 1ULL << (sig - 1);
	return v;
}

static void dkm_fill_proc_creat(struct dkm_proc_creat *pc,
				const struct linux_binprm *bprm,
				const char *path, const char *r_node)
{
	sigset_t ignored;
	int sig;

	strscpy(pc->r_node, r_node, sizeof(pc->r_node));
	strscpy(pc->o_node, dkm_this_node(), sizeof(pc->o_node));
	strscpy(pc->file_name, path, sizeof(pc->file_name));
	pc->o_pid = task_tgid_nr(current);
	pc->argc = bprm->argc;
	pc->envc = bprm->envc;
	pc->arg_len = bprm->exec - bprm->p;
	pc->uid = from_kuid(&init_user_ns, current_euid());
	pc->gid = from_kgid(&init_user_ns, current_egid());
	pc->umask = current_umask();
	pc->nice = task_nice(current);
	pc->fd_mask = dkm_fd_mask();

	sigemptyset(&ignored);
	spin_lock_irq(&current->sighand->siglock);
	for (sig = 1; sig <= _NSIG; sig++)
		if (current->sighand->action[sig - 1].sa.sa_handler == SIG_IGN)
			sigaddset(&ignored, sig);
	pc->sig_blocked = dkm_sigset_to_u64(&current->blocked);
	spin_unlock_irq(&current->sighand->siglock);
	pc->sig_ignored = dkm_sigset_to_u64(&ignored);
}

/*
 * A shadow task must notice every signal so it can pass it on: nothing may
 * be blocked, and nothing that is not ignored may keep its default action,
 * because fatal default actions are carried out by the sender.
 */
static void dkm_shadow_setup_signals(void)
{
	sigset_t none;
	int sig;

	spin_lock_irq(&current->sighand->siglock);
	for (sig = 1; sig <= _NSIG; sig++) {
		struct k_sigaction *ka = &current->sighand->action[sig - 1];

		if (sig == SIGKILL || sig == SIGSTOP || sig == SIGCHLD ||
		    sig == SIGURG || ka->sa.sa_handler == SIG_IGN)
			continue;
		ka->sa.sa_handler = DKM_SIG_CATCH;
		ka->sa.sa_flags = 0;
		sigemptyset(&ka->sa.sa_mask);
	}
	spin_unlock_irq(&current->sighand->siglock);

	sigemptyset(&none);
	set_current_blocked(&none);
}

static void dkm_shadow_abort(struct dkm_task *sh)
{
	dkm_task_set(current, NULL);
	spin_lock(&dkm_lock);
	list_del_init(&sh->shadows);
	sh->task = NULL;
	spin_unlock(&dkm_lock);
	dkm_task_put(sh);
}

/*
 * The binary format handler. It is first in the list, so it sees every
 * execve() before the real loaders do, where dkm_execve() was called from
 * do_execve() in 1999. -ENOEXEC means "not ours": the program is loaded
 * locally by the next handler.
 */
static int dkm_load_binary(struct linux_binprm *bprm)
{
	char this_node[DKM_NODE_LEN], r_node[DKM_NODE_LEN];
	struct dkm_request *r;
	struct dkm_task *sh;
	unsigned long arg_len, argv_len = 0;
	const char *path, *s;
	char *pathbuf = NULL;
	int ret, i;

	if (!READ_ONCE(dkm_ikcd_pid) || !current->mm ||
	    (current->flags & PF_KTHREAD) || is_global_init(current) ||
	    current->dkm || current->ptrace || dkm_ikcd_is(current) ||
	    bprm->interp != bprm->filename || bprm->have_execfd)
		return -ENOEXEC;

	path = bprm->filename;
	if (path[0] != '/') {
		pathbuf = kmalloc(PATH_MAX, GFP_KERNEL);
		if (!pathbuf)
			return -ENOEXEC;
		path = file_path(bprm->file, pathbuf, PATH_MAX);
		if (IS_ERR(path))
			goto local;
	}
	if (strlen(path) >= DKM_PATH_LEN)
		goto local;
	strscpy(this_node, dkm_this_node(), sizeof(this_node));

	/* Which node is the best one for this program? */
	r = dkm_req_alloc(DKM_REQ_MAP, DKM_PATH_LEN, 0, false);
	if (!r)
		goto local;
	strscpy(r->hdr, path, DKM_PATH_LEN);
	dkm_stat(DKM_STAT_EXEC_ASKED);
	ret = dkm_do_req(r, DKM_MAP_TIMEOUT, false);
	strscpy(r_node, r->r_node, sizeof(r_node));
	dkm_req_put(r);
	if (ret || !r_node[0] || !strcmp(r_node, this_node))
		goto local;

	/* Another node: have the process created there. */
	arg_len = bprm->exec - bprm->p;
	if (arg_len > DKM_MAX_ARGS)
		goto fallback;
	r = dkm_req_alloc(DKM_REQ_PROC_CREAT, sizeof(struct dkm_proc_creat),
			  arg_len, false);
	sh = dkm_task_alloc(DKM_ROLE_SHADOW);
	if (!r || !sh)
		goto nomem;
	if (access_remote_vm(bprm->mm, bprm->p, r->data, arg_len, FOLL_FORCE) !=
	    arg_len)
		goto nomem;
	dkm_fill_proc_creat(r->hdr, bprm, path, r_node);

	sh->o_pid = task_tgid_nr(current);
	strscpy(sh->o_node, this_node, sizeof(sh->o_node));
	strscpy(sh->r_node, r_node, sizeof(sh->r_node));
	strscpy(sh->file_name, path, sizeof(sh->file_name));
	sh->kill_req = dkm_signal_req(sh, SIGKILL);
	sh->task = current;
	dkm_task_set(current, sh);
	spin_lock(&dkm_lock);
	list_add_tail(&sh->shadows, &dkm_shadows);
	spin_unlock(&dkm_lock);

	ret = dkm_do_req(r, DKM_CREAT_TIMEOUT, false);
	if (ret || r->r_pid <= 0) {
		dkm_req_put(r);
		dkm_shadow_abort(sh);
		goto fallback;
	}
	sh->r_pid = r->r_pid;

	/* length of the argv strings, for /proc/<pid>/cmdline */
	s = r->data;
	for (i = 0; i < bprm->argc && argv_len < arg_len; i++)
		argv_len += strnlen(s + argv_len, arg_len - argv_len) + 1;
	if (argv_len > arg_len)
		argv_len = arg_len;
	dkm_req_put(r);
	kfree(pathbuf);

	/*
	 * The process now runs on the other node. Complete the exec into an
	 * empty image: from here on this task is its shadow.
	 */
	ret = begin_new_exec(bprm);
	if (ret)
		return ret;
	setup_new_exec(bprm);
	ret = setup_arg_pages(bprm, STACK_TOP, EXSTACK_DEFAULT);
	if (ret)
		return ret;
	current->mm->arg_start = bprm->p;
	current->mm->arg_end = bprm->p + argv_len;
	current->mm->env_start = current->mm->arg_end;
	current->mm->env_end = bprm->p + arg_len;
	finalize_exec(bprm);
	dkm_shadow_setup_signals();

	spin_lock(&dkm_lock);
	sh->committed = true;
	spin_unlock(&dkm_lock);
	dkm_stat(DKM_STAT_EXEC_DISTRIBUTED);
	return 0;

nomem:
	dkm_req_put(r);
	dkm_task_put(sh);
fallback:
	dkm_stat(DKM_STAT_EXEC_FALLBACK);
local:
	kfree(pathbuf);
	return -ENOEXEC;
}

static struct linux_binfmt dkm_format = {
	.module		= THIS_MODULE,
	.load_binary	= dkm_load_binary,
};

/*
 * dkmctl()
 */

static int dkm_get_info(pid_t pid, struct dkm_req_argv *a)
{
	struct dkm_info *info;
	struct task_struct *tsk;
	struct dkm_task *d;
	int err = 0;

	info = kzalloc_obj(*info);
	if (!info)
		return -ENOMEM;

	rcu_read_lock();
	tsk = pid ? find_task_by_vpid(pid) : current;
	if (tsk)
		get_task_struct(tsk);
	rcu_read_unlock();
	if (!tsk) {
		kfree(info);
		return -ESRCH;
	}
	d = dkm_task_get(tsk);
	put_task_struct(tsk);

	if (d) {
		info->role = d->role;
		info->o_pid = d->o_pid;
		info->r_pid = d->r_pid;
		memcpy(info->o_node, d->o_node, sizeof(info->o_node));
		memcpy(info->r_node, d->r_node, sizeof(info->r_node));
		memcpy(info->file_name, d->file_name, sizeof(info->file_name));
		dkm_task_put(d);
	} else {
		strscpy(info->o_node, dkm_this_node(), sizeof(info->o_node));
		strscpy(info->r_node, dkm_this_node(), sizeof(info->r_node));
	}
	if (copy_to_user(u64_to_user_ptr(a->arg0), info, sizeof(*info)))
		err = -EFAULT;
	kfree(info);
	return err;
}

SYSCALL_DEFINE4(dkmctl, int, cmd, pid_t, pid, int, req,
		struct dkm_req_argv __user *, uargv)
{
	struct dkm_req_argv a = {};

	if (uargv && copy_from_user(&a, uargv, sizeof(a)))
		return -EFAULT;

	if (cmd == DKM_GET_INFO)
		return dkm_get_info(pid, &a);

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	switch (cmd) {
	case DKM_IKCD_REG:
		return dkm_ikcd_reg();
	case DKM_IKCD_UNREG:
		dkm_ikcd_unreg(task_tgid(current));
		return 0;
	case DKM_SET_DISTRIBUTED:
		return dkm_set_distributed(&a);
	}

	/* the rest is the kii proper: only the registered ikcd may use it */
	if (!dkm_ikcd_is(current))
		return -EPERM;

	switch (cmd) {
	case DKM_GET_REQ:
		return dkm_get_req(&a);
	case DKM_GET_ARGS:
		return dkm_get_args(pid, req, &a);
	case DKM_PUT_RESP:
		return dkm_put_resp(pid, req, &a);
	case DKM_RSYSCALL:
		return dkm_rsyscall(pid, &a);
	case DKM_REMOTE_EXIT:
		return dkm_remote_exit(pid, (int)a.arg0);
	case DKM_CANCEL:
		return dkm_cancel(pid, (u32)a.arg0);
	}
	return -EINVAL;
}

/*
 * /proc
 */

#ifdef CONFIG_PROC_FS
static const char * const dkm_role_names[] = {
	[DKM_ROLE_LOCAL]	= "local",
	[DKM_ROLE_SHADOW]	= "shadow",
	[DKM_ROLE_DISTRIBUTED]	= "distributed",
};

/* /proc/<pid>/dkm */
int proc_pid_dkm(struct seq_file *m, struct pid_namespace *ns,
		 struct pid *pid, struct task_struct *task)
{
	struct dkm_task *d = dkm_task_get(task);

	if (!d) {
		seq_printf(m, "role:\tlocal\nnode:\t%s\n", dkm_this_node());
		return 0;
	}
	seq_printf(m, "role:\t%s\n", dkm_role_names[d->role]);
	seq_printf(m, "node:\t%s\n", dkm_this_node());
	seq_printf(m, "o_node:\t%s\no_pid:\t%d\n", d->o_node, d->o_pid);
	seq_printf(m, "r_node:\t%s\nr_pid:\t%d\n", d->r_node, d->r_pid);
	if (d->file_name[0])
		seq_printf(m, "file:\t%s\n", d->file_name);
	dkm_task_put(d);
	return 0;
}

static const char * const dkm_stat_names[DKM_NR_STATS] = {
	[DKM_STAT_EXEC_ASKED]		= "exec_asked",
	[DKM_STAT_EXEC_DISTRIBUTED]	= "exec_distributed",
	[DKM_STAT_EXEC_FALLBACK]	= "exec_fallback",
	[DKM_STAT_TASKS_RECEIVED]	= "tasks_received",
	[DKM_STAT_OPS_FORWARDED]	= "ops_forwarded",
	[DKM_STAT_OPS_SERVED]		= "ops_served",
	[DKM_STAT_SIGNALS_FORWARDED]	= "signals_forwarded",
};

/* /proc/dkm */
static int dkm_proc_show(struct seq_file *m, void *v)
{
	struct dkm_request *r;
	struct dkm_task *sh;
	int i, pending = 0;

	seq_printf(m, "node:\t%s\n", dkm_this_node());

	spin_lock(&dkm_lock);
	if (dkm_ikcd_pid)
		seq_printf(m, "ikcd:\t%d\n", pid_nr(dkm_ikcd_pid));
	else
		seq_puts(m, "ikcd:\tnot registered\n");
	list_for_each_entry(r, &dkm_requests, list)
		pending++;
	seq_printf(m, "requests_pending:\t%d\n", pending);
	for (i = 0; i < DKM_NR_STATS; i++)
		seq_printf(m, "%s:\t%ld\n", dkm_stat_names[i],
			   atomic_long_read(&dkm_stats[i]));
	list_for_each_entry(sh, &dkm_shadows, shadows)
		seq_printf(m, "shadow:\t%d -> %s:%d %s\n", sh->o_pid,
			   sh->r_node, sh->r_pid, sh->file_name);
	spin_unlock(&dkm_lock);
	return 0;
}
#endif /* CONFIG_PROC_FS */

static int __init dkm_init(void)
{
	insert_binfmt(&dkm_format);
#ifdef CONFIG_PROC_FS
	proc_create_single("dkm", 0444, NULL, dkm_proc_show);
#endif
	return 0;
}
late_initcall(dkm_init);
