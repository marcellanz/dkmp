/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * csl, capability and system information logging functions
 *
 * Messages go to stderr, or to syslog when csd runs as a daemon.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <syslog.h>

#include "csl.h"

static int cs_use_syslog;

void cs_log_init(int use_syslog)
{
	cs_use_syslog = use_syslog;
	if (use_syslog)
		openlog("csd", LOG_PID, LOG_DAEMON);
}

static void cs_vlog(const char *fmt, va_list ap)
{
	if (cs_use_syslog) {
		vsyslog(LOG_INFO, fmt, ap);
	} else {
		fputs("csd: ", stderr);
		vfprintf(stderr, fmt, ap);
	}
}

void cs_log_err(int priority, const char *fmt, ...)
{
	va_list ap;

	(void)priority;
	va_start(ap, fmt);
	cs_vlog(fmt, ap);
	va_end(ap);
}

void cs_log_exit(int priority, const char *fmt, ...)
{
	va_list ap;

	(void)priority;
	va_start(ap, fmt);
	cs_vlog(fmt, ap);
	va_end(ap);
	exit(1);
}
