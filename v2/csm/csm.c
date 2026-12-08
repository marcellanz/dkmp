/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * csm, capability and system information modifier
 *
 * Query and modify the database of the csd on any node.
 *
 *   csm <node>                    interactive, prompt "csm> "
 *   csm <node> get <key>
 *   csm <node> set <key> <value>
 *   csm <node> del <key>
 *   csm <node> ls <key>
 *   csm <node> cap <requirements>
 *   csm <node> tree [key]         everything below a key, as key=value lines
 */
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../include/cs.h"
#include "../csd/csp.h"

static int sockfd;
static struct sockaddr_in servaddr;

/* one request, one response; returns 0 on CS_RESP_SUCC */
static int csm_request(const char *packet, int len, char *data, size_t dsize)
{
	struct timeval tv = { 2, 0 };
	char resp[CSP_MAXPACKET_SIZE];
	char resp_type, resp_err;
	fd_set rset;
	int n;

	data[0] = '\0';
	if (sendto(sockfd, packet, len, 0, (struct sockaddr *)&servaddr, sizeof(servaddr)) < 0)
		return -1;
	FD_ZERO(&rset);
	FD_SET(sockfd, &rset);
	if (select(sockfd + 1, &rset, NULL, NULL, &tv) <= 0) {
		fprintf(stderr, "csm: no response from csd\n");
		return -1;
	}
	n = recvfrom(sockfd, resp, sizeof(resp), 0, NULL, NULL);
	if (n < 0 || csp_unpack_resp_packet(resp, n, &resp_type, &resp_err, data, dsize) < 0)
		return -1;
	return resp_err == CS_RESP_SUCC ? 0 : 1;
}

static int csm_db(char type, const char *key, const char *value, char *data, size_t dsize)
{
	char packet[CSP_MAXPACKET_SIZE];
	int len = csp_pack_dbreq_packet(packet, sizeof(packet), key, value, type);

	if (len < 0)
		return -1;
	return csm_request(packet, len, data, dsize);
}

/* print key=value for a key and everything below it */
static void csm_tree(const char *key)
{
	static char data[CSP_MAXPACKET_SIZE];
	char *names, *name, *save, sub[KSIZE];

	if (strcmp(key, ".") && csm_db(CS_GET, key, NULL, data, sizeof(data)) == 0)
		printf("%s=%s\n", key, data);
	if (csm_db(CS_LS, key, NULL, data, sizeof(data)) != 0)
		return;
	names = strdup(data);
	for (name = strtok_r(names, " ", &save); name; name = strtok_r(NULL, " ", &save)) {
		snprintf(sub, sizeof(sub), "%s%s%s", strcmp(key, ".") ? key : "", ".", name);
		csm_tree(sub);
	}
	free(names);
}

static int csm_command(const char *type, const char *key, const char *value)
{
	static char data[CSP_MAXPACKET_SIZE];
	char packet[CSP_MAXPACKET_SIZE];
	int ret, len;

	if (!strcmp(type, "tree")) {
		csm_tree(key[0] ? key : ".");
		return 0;
	}
	if (!strcmp(type, "cap")) {
		char req[MAXLINE];

		snprintf(req, sizeof(req), "%s%s%s", key, value[0] ? " " : "", value);
		len = csp_pack_capreq_packet(packet, sizeof(packet), CS_CAPEXEC, req);
		ret = len < 0 ? -1 : csm_request(packet, len, data, sizeof(data));
	} else if (!strcmp(type, "set")) {
		ret = csm_db(CS_SET, key, value, data, sizeof(data));
	} else if (!strcmp(type, "get")) {
		ret = csm_db(CS_GET, key, NULL, data, sizeof(data));
	} else if (!strcmp(type, "del")) {
		ret = csm_db(CS_DEL, key, NULL, data, sizeof(data));
	} else if (!strcmp(type, "ls")) {
		ret = csm_db(CS_LS, key, NULL, data, sizeof(data));
	} else {
		printf("invalid action specified\n");
		return 2;
	}
	if (ret == 0) {
		if (data[0])
			printf("%s\n", data);
	} else {
		printf("error from csd\n");
	}
	return ret ? 1 : 0;
}

static void csm_cli(FILE *fp)
{
	char line[MAXLINE], type[32], key[KSIZE], value[MAXLINE];

	fputs("csm> ", stdout);
	fflush(stdout);
	while (fgets(line, sizeof(line), fp)) {
		type[0] = key[0] = value[0] = '\0';
		sscanf(line, "%31s %511s %4095[^\n]", type, key, value);
		if (!strcmp(type, "quit"))
			return;
		if (type[0])
			csm_command(type, key, value);
		fputs("csm> ", stdout);
		fflush(stdout);
	}
}

int main(int argc, char **argv)
{
	struct hostent *hptr;
	char value[MAXLINE] = "";
	int i;

	if (argc < 2) {
		fprintf(stderr, "usage: csm <node> [get|set|del|ls|cap|tree <key> [value]]\n");
		return 1;
	}
	hptr = gethostbyname(argv[1]);
	if (!hptr || hptr->h_addrtype != AF_INET) {
		fprintf(stderr, "gethostbyname error for %s\n", argv[1]);
		return 1;
	}
	memset(&servaddr, 0, sizeof(servaddr));
	servaddr.sin_family = AF_INET;
	servaddr.sin_port = htons(CSD_PORT);
	memcpy(&servaddr.sin_addr, hptr->h_addr_list[0], sizeof(servaddr.sin_addr));
	sockfd = socket(AF_INET, SOCK_DGRAM, 0);

	if (argc == 2) {
		csm_cli(stdin);
		return 0;
	}
	for (i = 4; i < argc; i++) {
		if (i > 4)
			strncat(value, " ", sizeof(value) - strlen(value) - 1);
		strncat(value, argv[i], sizeof(value) - strlen(value) - 1);
	}
	return csm_command(argv[2], argc > 3 ? argv[3] : "", value);
}
