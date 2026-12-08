/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _CSC_H
#define _CSC_H
/*
 * csc.h, capability and system information collector header file
 */

#include <stddef.h>
#include "csdb.h"

const char *cs_hostname(void);
void csc_app_key(char *key, size_t size, const char *app, const char *sub);

int csc_node_is_alive(const char *node_name);
int csc_node_not_alive(const char *node_name);
void csc_expire_alive_nodes(void);

int csc_do_def_req_for_alive_nodes(void);
int csc_read_default_db_requests_from_file(const char *path);
int csc_read_registered_apps_from_file(const char *path);
int csc_dump_db_to_file(const char *path, const char *key);
int csc_read_db_from_file(const char *path);

int csc_cap_to_exec(const char *requirements);
int csc_scan_libs_for_app(const char *appname);
int csc_get_libs_for_app(const char *appname, char **libs);
int csc_scan_libs(void);
int csc_update_cap_nodes_for_apps(void);
int csc_update_cap_nodes_for_app(const char *app);

int csc_set_load(void);
int csc_set_uptime(void);
int csc_set_mem(void);
int csc_set_cpu(void);
void csc_set_dynamic_values(void);

#endif
