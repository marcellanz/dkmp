/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _CSP_H
#define _CSP_H
/*
 * csp.h, capability and system information protocol header file
 *
 * All packets are UDP datagrams to port 7678. Lengths are 16 bit, network
 * byte order (1 byte in hello packets).
 *
 *   request    | version | CS_REQ | request type | key len | key | [value len | value]
 *   capability | version | CS_CAP | CS_CAPEXEC   | data len | data
 *   hello      | version | CS_HELLO | len | node | len | avg1 | len | avg5 |
 *              | len | avg15 | len | active | 0
 *   response   | version | CS_RESP_WDATA | errno | data len | data
 *              | version | CS_RESP_NDATA | errno
 */

#include <stddef.h>

struct cs_hello {
	char node[65];
	char loadavg1[32];
	char loadavg5[32];
	char loadavg15[32];
	char active[32];	/* runnable processes; not in the 1999 packet */
};

int csp_pack_hello_packet(char *packet, size_t size, const struct cs_hello *h);
int csp_unpack_hello_packet(const char *packet, size_t len, struct cs_hello *h);
int csp_pack_dbreq_packet(char *packet, size_t size, const char *key,
			  const char *value, char type);
int csp_unpack_dbreq_request(const char *packet, size_t len, char *type,
			     char *key, size_t ksize, char *value, size_t vsize);
int csp_pack_capreq_packet(char *packet, size_t size, char type, const char *data);
int csp_unpack_capreq_packet(const char *packet, size_t len, char *type,
			     char *data, size_t dsize);
int csp_pack_resp_packet(char *packet, size_t size, char type, char err,
			 const char *data);
int csp_unpack_resp_packet(const char *packet, size_t len, char *type, char *err,
			   char *data, size_t dsize);
int csp_det_packet_type(const char *packet, size_t len, char *version, char *type);

#endif
