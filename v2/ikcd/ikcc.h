/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _IKCC_H
#define _IKCC_H
/*
 * ikcc.h, inter kernel communication children header file
 */

#include "../include/ikc.h"

void ikcc_init(void);
int ikcc_create(struct ikc_request *request);
int ikcc_go(pid_t r_pid, const char *o_node, pid_t o_pid, int go);
int ikcc_signal(pid_t r_pid, const char *o_node, pid_t o_pid, int sig);
void ikcc_forget(pid_t r_pid);
void ikcc_reap_stale(void);

#endif
