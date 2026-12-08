/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * ikcp, inter kernel communication protocol
 *
 * Packing and unpacking of the packets ikcd's send each other. The reader
 * never goes past the end of what was received; a packet that is too short
 * for its type is rejected as a whole.
 */
#include <arpa/inet.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>

#include "ikcp.h"

struct ikcp_buf {
	char *p;
	int len;
	int off;
	int bad;
};

static void put_bytes(struct ikcp_buf *b, const void *v, int n)
{
	if (b->bad || n < 0 || b->off + n > b->len) {
		b->bad = 1;
		return;
	}
	memcpy(b->p + b->off, v, n);
	b->off += n;
}

static void put_u8(struct ikcp_buf *b, uint8_t v)
{
	put_bytes(b, &v, 1);
}

static void put_u16(struct ikcp_buf *b, uint16_t v)
{
	v = htons(v);
	put_bytes(b, &v, 2);
}

static void put_u32(struct ikcp_buf *b, uint32_t v)
{
	v = htonl(v);
	put_bytes(b, &v, 4);
}

static void put_u64(struct ikcp_buf *b, uint64_t v)
{
	put_u32(b, (uint32_t)(v >> 32));
	put_u32(b, (uint32_t)v);
}

static void put_block(struct ikcp_buf *b, const void *v, uint32_t n)
{
	if (n > 0xffff) {
		b->bad = 1;
		return;
	}
	put_u16(b, (uint16_t)n);
	put_bytes(b, v, n);
}

static void put_str(struct ikcp_buf *b, const char *s)
{
	put_block(b, s, strlen(s));
}

static void get_bytes(struct ikcp_buf *b, void *v, int n)
{
	if (b->bad || n < 0 || b->off + n > b->len) {
		b->bad = 1;
		memset(v, 0, n > 0 ? n : 0);
		return;
	}
	memcpy(v, b->p + b->off, n);
	b->off += n;
}

static uint8_t get_u8(struct ikcp_buf *b)
{
	uint8_t v;

	get_bytes(b, &v, 1);
	return v;
}

static uint16_t get_u16(struct ikcp_buf *b)
{
	uint16_t v;

	get_bytes(b, &v, 2);
	return ntohs(v);
}

static uint32_t get_u32(struct ikcp_buf *b)
{
	uint32_t v;

	get_bytes(b, &v, 4);
	return ntohl(v);
}

static uint64_t get_u64(struct ikcp_buf *b)
{
	uint64_t hi = get_u32(b);

	return hi << 32 | get_u32(b);
}

/* a string into a fixed buffer */
static void get_str(struct ikcp_buf *b, char *s, int size)
{
	int n = get_u16(b);

	if (n >= size) {
		b->bad = 1;
		n = 0;
	}
	get_bytes(b, s, n);
	s[b->bad ? 0 : n] = '\0';
}

/* a block into a new buffer; one more byte is allocated and set to 0 */
static char *get_block(struct ikcp_buf *b, uint32_t *len)
{
	int n = get_u16(b);
	char *v;

	*len = 0;
	if (b->bad || b->off + n > b->len) {
		b->bad = 1;
		return NULL;
	}
	v = malloc(n + 1);
	if (!v) {
		b->bad = 1;
		return NULL;
	}
	get_bytes(b, v, n);
	v[n] = '\0';
	*len = n;
	return v;
}

/*
 * Determine version, type and request id of a received packet.
 */
int ikcp_det_packet_type(const char *packet, int len, char *version, char *type,
			 unsigned short *request_id)
{
	uint16_t id;

	if (!packet || len < IKC_PACKET_HDR_LEN)
		return -1;
	*version = packet[0];
	*type = packet[1];
	memcpy(&id, packet + 2, 2);
	*request_id = ntohs(id);
	return 0;
}

static void put_header(struct ikcp_buf *b, int type, unsigned short request_id)
{
	put_u8(b, IKC_VERSION);
	put_u8(b, (uint8_t)type);
	put_u16(b, request_id);
}

/*
 * Pack an outgoing request. Returns the packet length, -1 if it does not fit.
 */
int ikcp_pack_request(char *packet, int size, unsigned short request_id,
		      const struct ikc_request *req)
{
	struct ikcp_buf b = { packet, size, 0, 0 };

	put_header(&b, req->req, request_id);
	switch (req->req) {
	case IKC_PROC_CREAT_REQ: {
		const struct dkm_proc_creat *pc = &req->u.creat;

		put_u32(&b, pc->o_pid);
		put_str(&b, pc->o_node);
		put_str(&b, pc->file_name);
		put_u32(&b, pc->argc);
		put_u32(&b, pc->envc);
		put_u32(&b, pc->uid);
		put_u32(&b, pc->gid);
		put_u32(&b, pc->umask);
		put_u32(&b, pc->nice);
		put_u32(&b, pc->fd_mask);
		put_u64(&b, pc->sig_ignored);
		put_u64(&b, pc->sig_blocked);
		put_block(&b, req->data, req->data_len);
		break;
	}
	case IKC_PROC_GO_REQ:
		put_u32(&b, req->r_pid);
		put_u32(&b, req->o_pid);
		put_str(&b, req->o_node);
		put_u8(&b, req->go);
		break;
	case IKC_SYSCALL_REQ: {
		const struct dkm_syscall *sc = &req->u.sc;

		put_u32(&b, sc->pid);
		put_u32(&b, sc->r_pid);
		put_u32(&b, sc->cookie);
		put_u32(&b, sc->op);
		put_u32(&b, sc->fd);
		put_u32(&b, sc->flags);
		put_u32(&b, sc->mode);
		put_u64(&b, sc->arg);
		put_u8(&b, sc->noreply);
		put_block(&b, req->data, req->data_len);
		break;
	}
	case IKC_SYSCALL_RET_REQ: {
		const struct dkm_sysret *sr = &req->u.sr;

		put_u32(&b, sr->pid);
		put_u32(&b, sr->cookie);
		put_u64(&b, sr->ret);
		put_block(&b, req->data, req->data_len);
		break;
	}
	case IKC_SIGNAL_REQ:
		put_u32(&b, req->u.sig.pid);
		put_u32(&b, req->u.sig.o_pid);
		put_str(&b, req->o_node);
		put_u32(&b, req->u.sig.sig);
		break;
	case IKC_CANCEL_REQ:
		put_u32(&b, req->u.cancel.pid);
		put_u32(&b, req->u.cancel.cookie);
		break;
	case IKC_EXIT_REQ:
		put_u32(&b, req->u.exit.pid);
		put_u32(&b, req->u.exit.r_pid);
		put_u32(&b, req->u.exit.status);
		break;
	default:
		return -1;
	}
	return b.bad ? -1 : b.off;
}

/*
 * Unpack a received request into a request structure whose type is already
 * set. Returns -1 if the packet is malformed.
 */
int ikcp_unpack_request(const char *packet, int len, struct ikc_request *req)
{
	struct ikcp_buf b = { (char *)packet, len, IKC_PACKET_HDR_LEN, 0 };

	switch (req->req) {
	case IKC_PROC_CREAT_REQ: {
		struct dkm_proc_creat *pc = &req->u.creat;

		pc->o_pid = get_u32(&b);
		get_str(&b, pc->o_node, sizeof(pc->o_node));
		get_str(&b, pc->file_name, sizeof(pc->file_name));
		pc->argc = get_u32(&b);
		pc->envc = get_u32(&b);
		pc->uid = get_u32(&b);
		pc->gid = get_u32(&b);
		pc->umask = get_u32(&b);
		pc->nice = get_u32(&b);
		pc->fd_mask = get_u32(&b);
		pc->sig_ignored = get_u64(&b);
		pc->sig_blocked = get_u64(&b);
		req->data = get_block(&b, &req->data_len);
		pc->arg_len = req->data_len;
		req->o_pid = pc->o_pid;
		strcpy(req->o_node, pc->o_node);
		break;
	}
	case IKC_PROC_GO_REQ:
		req->r_pid = get_u32(&b);
		req->o_pid = get_u32(&b);
		get_str(&b, req->o_node, sizeof(req->o_node));
		req->go = get_u8(&b);
		break;
	case IKC_SYSCALL_REQ: {
		struct dkm_syscall *sc = &req->u.sc;

		sc->pid = get_u32(&b);
		sc->r_pid = get_u32(&b);
		sc->cookie = get_u32(&b);
		sc->op = get_u32(&b);
		sc->fd = get_u32(&b);
		sc->flags = get_u32(&b);
		sc->mode = get_u32(&b);
		sc->arg = get_u64(&b);
		sc->noreply = get_u8(&b);
		req->data = get_block(&b, &req->data_len);
		sc->data_len = req->data_len;
		req->o_pid = sc->pid;
		req->r_pid = sc->r_pid;
		break;
	}
	case IKC_SYSCALL_RET_REQ: {
		struct dkm_sysret *sr = &req->u.sr;

		sr->pid = get_u32(&b);
		sr->cookie = get_u32(&b);
		sr->ret = get_u64(&b);
		req->data = get_block(&b, &req->data_len);
		sr->data_len = req->data_len;
		req->r_pid = sr->pid;
		break;
	}
	case IKC_SIGNAL_REQ:
		req->u.sig.pid = get_u32(&b);
		req->u.sig.o_pid = get_u32(&b);
		get_str(&b, req->o_node, sizeof(req->o_node));
		req->u.sig.sig = get_u32(&b);
		req->r_pid = req->u.sig.pid;
		req->o_pid = req->u.sig.o_pid;
		break;
	case IKC_CANCEL_REQ:
		req->u.cancel.pid = get_u32(&b);
		req->u.cancel.cookie = get_u32(&b);
		req->o_pid = req->u.cancel.pid;
		break;
	case IKC_EXIT_REQ:
		req->u.exit.pid = get_u32(&b);
		req->u.exit.r_pid = get_u32(&b);
		req->u.exit.status = get_u32(&b);
		req->o_pid = req->u.exit.pid;
		req->r_pid = req->u.exit.r_pid;
		break;
	default:
		return -1;
	}
	return b.bad ? -1 : 0;
}

/*
 * Pack the response to a processed request.
 */
int ikcp_pack_response(char *packet, int size, unsigned short request_id,
		       const struct ikc_request *req)
{
	struct ikcp_buf b = { packet, size, 0, 0 };

	if (req->req == IKC_PROC_CREAT_REQ) {
		put_header(&b, IKC_PROC_CREAT_RESP, request_id);
		put_u32(&b, req->status ? (uint32_t)-req->status : (uint32_t)req->r_pid);
	} else {
		put_header(&b, IKC_RESP, request_id);
		put_u32(&b, req->status);
	}
	return b.bad ? -1 : b.off;
}

/*
 * Unpack the response to an outgoing request: sets status and, for a
 * process creation, r_pid.
 */
int ikcp_unpack_response(const char *packet, int len, struct ikc_request *req)
{
	struct ikcp_buf b = { (char *)packet, len, IKC_PACKET_HDR_LEN, 0 };
	int32_t v;

	if (len < IKC_PACKET_HDR_LEN)
		return -1;
	v = (int32_t)get_u32(&b);
	if (b.bad)
		return -1;
	if (packet[1] == IKC_PROC_CREAT_RESP && req->req == IKC_PROC_CREAT_REQ) {
		req->r_pid = v > 0 ? v : 0;
		req->status = v > 0 ? 0 : (v ? -v : 5 /* EIO */);
	} else if (packet[1] == IKC_RESP && req->req != IKC_PROC_CREAT_REQ) {
		req->status = v;
	} else {
		return -1;
	}
	return 0;
}

/*
 * Timeout helper for recvfrom calls. Returns > 0 if data is waiting.
 */
int ikc_sock_read_timeout(int fd, int msec)
{
	struct pollfd pfd = { fd, POLLIN, 0 };

	return poll(&pfd, 1, msec);
}
