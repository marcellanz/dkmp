/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * dkmctl.h: user space access to the dkmctl() system call.
 *
 * In 1999 this was dkmctl_sys.c, one _syscall4() macro. The request and
 * structure names of the thesis are kept as aliases.
 */
#ifndef DKMCTL_H
#define DKMCTL_H

#include <stdint.h>
#include <sys/types.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <linux/dkm.h>

#ifndef __NR_dkmctl
#define __NR_dkmctl 473
#endif

/* names used in the thesis */
#define req_argv	dkm_req_argv
#define MAP_REQ		DKM_REQ_MAP
#define PROC_CREAT_REQ	DKM_REQ_PROC_CREAT

/* a pointer or a small value as an argument slot */
#define DKM_ARG(x)	((uint64_t)(uintptr_t)(x))

static inline int dkmctl(int cmd, pid_t pid, int req, struct dkm_req_argv *rq_argv)
{
	return syscall(__NR_dkmctl, cmd, pid, req, rq_argv);
}

#endif
