/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _CSL_H
#define _CSL_H
/*
 * csl.h, capability and system information logging header file
 */

void cs_log_init(int use_syslog);
void cs_log_err(int priority, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void cs_log_exit(int priority, const char *fmt, ...) __attribute__((format(printf, 2, 3), noreturn));

#endif
