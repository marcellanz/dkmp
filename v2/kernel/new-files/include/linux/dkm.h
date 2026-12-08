/* SPDX-License-Identifier: GPL-2.0 */
/*
 * DKM, Distributed Kernel Multiprocessing: hooks into the core kernel.
 */
#ifndef _LINUX_DKM_H
#define _LINUX_DKM_H

#include <linux/sched.h>
#include <linux/types.h>
#include <uapi/linux/dkm.h>

struct filename;
struct open_how;

#ifdef CONFIG_DKM

void dkm_fork(struct task_struct *child, struct task_struct *parent);
void dkm_free_task(struct task_struct *tsk);
void __dkm_exit_task(struct task_struct *tsk, int group_dead);
void __dkm_execve_done(void);
bool __dkm_open(int dfd, struct filename *name, struct open_how *how, int *res);

bool dkm_ikcd_is(struct task_struct *tsk);

struct seq_file;
struct pid_namespace;
struct pid;
int proc_pid_dkm(struct seq_file *m, struct pid_namespace *ns,
		 struct pid *pid, struct task_struct *task);

static inline void dkm_exit_task(struct task_struct *tsk, int group_dead)
{
	if (unlikely(tsk->dkm) || unlikely(dkm_ikcd_is(tsk)))
		__dkm_exit_task(tsk, group_dead);
}

/*
 * Tail of execve(): a task that has just turned into a shadow task stays
 * in the kernel and serves its distributed task from here.
 */
static inline void dkm_execve_done(void)
{
	if (unlikely(current->dkm))
		__dkm_execve_done();
}

/*
 * open() by a distributed task. Returns true if the open was forwarded to
 * the origin node; *res is then the new fd or a negative errno. Returns
 * false if the file is to be opened locally.
 */
static inline bool dkm_open(int dfd, struct filename *name, struct open_how *how,
			    int *res)
{
	if (likely(!current->dkm))
		return false;
	return __dkm_open(dfd, name, how, res);
}

#else /* !CONFIG_DKM */

static inline void dkm_fork(struct task_struct *child, struct task_struct *parent) { }
static inline void dkm_free_task(struct task_struct *tsk) { }
static inline void dkm_exit_task(struct task_struct *tsk, int group_dead) { }
static inline void dkm_execve_done(void) { }
static inline bool dkm_open(int dfd, struct filename *name, struct open_how *how,
			    int *res)
{
	return false;
}

#endif /* CONFIG_DKM */

#endif /* _LINUX_DKM_H */
