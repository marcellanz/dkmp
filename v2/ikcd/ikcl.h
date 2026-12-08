/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _IKCL_H
#define _IKCL_H
/*
 * ikcl.h, inter kernel communication logging header file
 */

extern int ikc_debug;

void ikc_log_init(int use_syslog);
void ikc_log_err(int priority, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void ikc_log_exit(int priority, const char *fmt, ...) __attribute__((format(printf, 2, 3), noreturn));

#define ikc_log_debug(...) do { if (ikc_debug) ikc_log_err(0, __VA_ARGS__); } while (0)

#endif
