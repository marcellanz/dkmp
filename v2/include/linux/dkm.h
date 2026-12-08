/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * DKM, Distributed Kernel Multiprocessing
 *
 * Interface between the kernel and the inter kernel communication daemon
 * (ikcd), called "kii" in the 1999 design. One system call, dkmctl(), plus
 * SIGUSR2 from the kernel to the registered ikcd.
 */
#ifndef _UAPI_LINUX_DKM_H
#define _UAPI_LINUX_DKM_H

#include <linux/types.h>

#define DKM_NODE_LEN	65	/* node name incl. NUL (NODE_LEN in 1999) */
#define DKM_PATH_LEN	257	/* program path incl. NUL */
#define DKM_MAX_IO	16384	/* payload of one forwarded read/write */
#define DKM_MAX_ARGS	32768	/* argv + envp strings of a distributed exec */

/*
 * dkmctl() commands. 2..13 keep the numbers of the 1999 interface.
 */
#define DKM_IKCD_REG		2	/* ikcd: register as the node's ikcd */
#define DKM_IKCD_UNREG		3	/* ikcd: unregister */
#define DKM_GET_REQ		10	/* ikcd: fetch pid/type of a pending request */
#define DKM_GET_ARGS		11	/* ikcd: fetch the arguments of that request */
#define DKM_PUT_RESP		12	/* ikcd: deliver the response, wake the task */
#define DKM_DO_REQ		13	/* kernel internal: signal ikcd and sleep */
/* added for the third stage (shadow and distributed tasks) */
#define DKM_SET_DISTRIBUTED	20	/* ikcd child: become a distributed task */
#define DKM_RSYSCALL		21	/* ikcd: hand a forwarded operation to a shadow task */
#define DKM_REMOTE_EXIT		22	/* ikcd: the distributed task of a shadow has exited */
#define DKM_CANCEL		23	/* ikcd: abandon a forwarded operation */
#define DKM_GET_INFO		24	/* anyone: DKM state of a task */

/*
 * Request types (kernel -> ikcd). 1 and 10 are from 1999.
 */
#define DKM_REQ_NOP		0
#define DKM_REQ_MAP		1	/* which node should run this program? */
#define DKM_REQ_PROC_CREAT	10	/* create the process on another node */
#define DKM_REQ_SYSCALL		11	/* distributed task -> shadow: do this for me */
#define DKM_REQ_SYSCALL_RET	13	/* shadow -> distributed task: result */
#define DKM_REQ_SIGNAL		14	/* shadow -> distributed task: signal */
#define DKM_REQ_CANCEL		15	/* distributed task -> shadow: abandon operation */
#define DKM_REQ_EXIT		16	/* distributed task -> shadow: I have exited */

#define DKM_MIN_REQ		1
#define DKM_MAX_REQ		16

/*
 * Request states, as in 1999.
 */
#define DKM_REQ_NOT_IN_PROGRESS	0
#define DKM_REQ_IN_GET_REQ	1
#define DKM_REQ_IN_GET_ARGS	2
#define DKM_REQ_IN_PUT_RESP	3
#define DKM_REQ_IN_DO_REQ	4
#define DKM_REQ_FINISHED	5

/*
 * Six untyped argument slots. In 1999 these were void pointers; they are
 * 64 bit wide now so the layout is the same for 32 and 64 bit callers.
 * A slot holds either a user pointer or a small value, depending on the
 * command:
 *
 * DKM_GET_REQ    arg0 -> __s32 pid, arg1 -> __s32 req, arg2 -> __u32 id,
 *                arg3 -> __u32 length of the request's data block
 * DKM_GET_ARGS   arg0 -> fixed arguments (see below), arg1 -> data block,
 *                arg2 =  size of the buffer at arg1, arg5 = id (0: any)
 * DKM_PUT_RESP   arg0 -> response (see below), arg1 -> data block,
 *                arg2 =  length of data, arg3 = errno-style status (0: ok),
 *                arg5 =  id (0: any)
 *
 * request            GET_ARGS arg0            PUT_RESP arg0
 * DKM_REQ_MAP        char[DKM_PATH_LEN]       node name (string)
 * DKM_REQ_PROC_CREAT struct dkm_proc_creat    __s32 pid on the remote node
 *                    (arg1: argv+envp block)
 * DKM_REQ_SYSCALL    struct dkm_syscall       struct dkm_sysret (+ data)
 * DKM_REQ_SYSCALL_RET struct dkm_sysret       (none, asynchronous)
 * DKM_REQ_SIGNAL     struct dkm_signal        (none, asynchronous)
 * DKM_REQ_CANCEL     struct dkm_cancel        (none, asynchronous)
 * DKM_REQ_EXIT       struct dkm_exit          (none, asynchronous)
 *
 * Asynchronous requests have no waiting task; they are gone once ikcd has
 * fetched their arguments.
 */
struct dkm_req_argv {
	__aligned_u64 arg0;
	__aligned_u64 arg1;
	__aligned_u64 arg2;
	__aligned_u64 arg3;
	__aligned_u64 arg4;
	__aligned_u64 arg5;
};

/* DKM_REQ_PROC_CREAT: everything the remote node needs to start the program */
struct dkm_proc_creat {
	char	r_node[DKM_NODE_LEN];	/* node chosen by the arbiter */
	char	o_node[DKM_NODE_LEN];	/* node the process comes from */
	char	file_name[DKM_PATH_LEN];
	__s32	o_pid;
	__u32	argc;
	__u32	envc;
	__u32	arg_len;		/* bytes of argv+envp strings */
	__u32	uid;
	__u32	gid;
	__u32	umask;
	__s32	nice;
	__u32	fd_mask;		/* fds 0..31 that stay open across exec */
	__aligned_u64 sig_ignored;	/* signals 1..64 set to SIG_IGN */
	__aligned_u64 sig_blocked;
};

/* Operations a distributed task forwards to its shadow task */
#define DKM_OP_READ	1	/* fd, arg = count */
#define DKM_OP_WRITE	2	/* fd, data */
#define DKM_OP_OPEN	3	/* flags, mode, data = path; returns origin fd */
#define DKM_OP_CLOSE	4	/* fd */
#define DKM_OP_LSEEK	5	/* fd, arg = offset, flags = whence */
#define DKM_OP_IOCTL	6	/* fd, flags = cmd, arg = value, data in/out */

struct dkm_syscall {
	char	node[DKM_NODE_LEN];	/* origin node: where the shadow task is */
	__s32	pid;			/* pid of the shadow task */
	__s32	r_pid;			/* pid of the distributed task */
	__u32	cookie;			/* identifies this operation */
	__u32	op;
	__s32	fd;
	__u32	flags;
	__u32	mode;
	__u32	data_len;
	__u32	noreply;		/* no result wanted (close on release) */
	__aligned_u64 arg;
};

struct dkm_sysret {
	char	node[DKM_NODE_LEN];	/* remote node: where the distributed task is */
	__s32	pid;			/* pid of the distributed task */
	__u32	cookie;
	__u32	data_len;
	__aligned_u64 ret;		/* result or negative errno, as __s64 */
};

struct dkm_signal {
	char	node[DKM_NODE_LEN];	/* remote node */
	__s32	pid;			/* pid of the distributed task */
	__s32	o_pid;			/* pid of the shadow task */
	__s32	sig;
};

struct dkm_cancel {
	char	node[DKM_NODE_LEN];	/* origin node */
	__s32	pid;			/* pid of the shadow task */
	__u32	cookie;
};

struct dkm_exit {
	char	node[DKM_NODE_LEN];	/* origin node */
	__s32	pid;			/* pid of the shadow task */
	__s32	r_pid;
	__s32	status;			/* wait status of the distributed task */
};

/* DKM_SET_DISTRIBUTED arg0 */
struct dkm_distributed {
	char	o_node[DKM_NODE_LEN];
	__s32	o_pid;
	__u32	fd_mask;		/* origin fds to mirror as remote files */
};

/* Roles of a task, DKM_GET_INFO and /proc/<pid>/dkm */
#define DKM_ROLE_LOCAL		0
#define DKM_ROLE_SHADOW		1
#define DKM_ROLE_DISTRIBUTED	2

/* DKM_GET_INFO arg0; pid 0 means the calling task */
struct dkm_info {
	__u32	role;
	__s32	o_pid;
	__s32	r_pid;
	char	o_node[DKM_NODE_LEN];
	char	r_node[DKM_NODE_LEN];
	char	file_name[DKM_PATH_LEN];
};

#endif /* _UAPI_LINUX_DKM_H */
