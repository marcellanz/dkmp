/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _CSD_H
#define _CSD_H
/*
 * csd.h, capability and system information daemon header file
 */

int cs_do_cap_request_for_node(const char *node_name, const char *requirements);
int cs_do_db_request_for_node(const char *node_name, const char *key);
void cs_block_signals_for_thread(void);
int cs_should_exit(void);

#endif
