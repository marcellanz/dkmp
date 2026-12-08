/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _IKCR_H
#define _IKCR_H
/*
 * ikcr.h, inter kernel communication request functions header file
 */

#include "../include/ikc.h"

extern char ikc_this_node[IKC_MAX_NODE_LEN];

unsigned int ikcr_pack_request_number(const struct sockaddr_in *cliaddr,
				      unsigned short request_id);
unsigned short ikcr_pack_request_id(unsigned char thread_id, unsigned short seq_number);
unsigned short ikcr_unpack_req_id(unsigned int request_nbr);
unsigned short ikcr_unpack_host_id(unsigned int request_nbr);
unsigned char ikcr_unpack_thread_id(unsigned int request_nbr);
unsigned short ikcr_unpack_seq_number(unsigned int request_nbr);

const char *ikcr_destination(const struct ikc_request *request);
int ikcr_proceed_outgoing_request(int sockfd, struct ikc_request *request,
				  unsigned char thread_id);
struct ikc_request *ikcr_unpack_incoming_request(const struct sockaddr_in *cliaddr,
						 socklen_t cli_len, const char *packet,
						 int len);
int ikcr_proceed_incoming_request(struct ikc_request *request);
int ikcr_respond_to_client(int sockfd, struct ikc_request *request);
int ikcr_best_node_for_app(const char *appname, char *best_node);

#endif
