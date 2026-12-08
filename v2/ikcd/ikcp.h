/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _IKCP_H
#define _IKCP_H
/*
 * ikcp.h, inter kernel communication protocol header file
 *
 * One request or response per UDP datagram, all integers in network byte
 * order, strings and blocks with a 16 bit length in front:
 *
 *   header            | version | type | request id (16) |
 *                     request id = thread id (6 bit) << 10 | sequence (10 bit)
 *
 *   PROC_CREAT_REQ    header | o_pid | o_node | file name | argc | envc |
 *                     uid | gid | umask | nice | fd mask |
 *                     ignored signals (64) | blocked signals (64) |
 *                     argv and envp strings
 *   PROC_CREAT_RESP   header | r_pid (negative errno on failure)
 *   PROC_GO_REQ       header | r_pid | o_pid | o_node | go
 *   SYSCALL_REQ       header | o_pid | r_pid | cookie | op | fd | flags |
 *                     mode | arg (64) | noreply | data
 *   SYSCALL_RET_REQ   header | r_pid | cookie | ret (64) | data
 *   SIGNAL_REQ        header | r_pid | o_pid | o_node | signal
 *   CANCEL_REQ        header | o_pid | cookie
 *   EXIT_REQ          header | o_pid | r_pid | wait status
 *   RESP              header | status (0 or errno)
 */

#include "../include/ikc.h"

int ikcp_det_packet_type(const char *packet, int len, char *version, char *type,
			 unsigned short *request_id);
int ikcp_pack_request(char *packet, int size, unsigned short request_id,
		      const struct ikc_request *req);
int ikcp_unpack_request(const char *packet, int len, struct ikc_request *req);
int ikcp_pack_response(char *packet, int size, unsigned short request_id,
		       const struct ikc_request *req);
int ikcp_unpack_response(const char *packet, int len, struct ikc_request *req);
int ikc_sock_read_timeout(int fd, int msec);

#endif
