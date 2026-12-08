/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ikcl, inter kernel communication logging functions
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <syslog.h>

#include "ikcl.h"

int ikc_debug;
static int ikc_use_syslog;

void ikc_log_init(int use_syslog)
{
	ikc_use_syslog = use_syslog;
	if (use_syslog)
		openlog("ikcd", LOG_PID, LOG_DAEMON);
}

static void ikc_vlog(const char *fmt, va_list ap)
{
	if (ikc_use_syslog) {
		vsyslog(LOG_INFO, fmt, ap);
	} else {
		char line[512];

		/* one write per message: several threads log */
		vsnprintf(line, sizeof(line), fmt, ap);
		fprintf(stderr, "ikcd: %s", line);
	}
}

void ikc_log_err(int priority, const char *fmt, ...)
{
	va_list ap;

	(void)priority;
	va_start(ap, fmt);
	ikc_vlog(fmt, ap);
	va_end(ap);
}

void ikc_log_exit(int priority, const char *fmt, ...)
{
	va_list ap;

	(void)priority;
	va_start(ap, fmt);
	ikc_vlog(fmt, ap);
	va_end(ap);
	exit(1);
}
