/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * csp, capability and system information protocol
 *
 * Packing and unpacking of the packets exchanged between csd's and between
 * csm and csd. Every unpack function checks the lengths in the packet
 * against the number of bytes that were received.
 */
#include <arpa/inet.h>
#include <stdint.h>
#include <string.h>

#include "../include/cs.h"
#include "csp.h"

static int put_u16(char *p, size_t v)
{
	uint16_t n = htons((uint16_t)v);

	memcpy(p, &n, 2);
	return 2;
}

static size_t get_u16(const char *p)
{
	uint16_t n;

	memcpy(&n, p, 2);
	return ntohs(n);
}

/* one length-prefixed field of a hello packet */
static int hello_put(char *packet, size_t size, size_t *off, const char *s)
{
	size_t n = strlen(s);

	if (n > 127 || *off + 1 + n > size)
		return -1;
	packet[(*off)++] = (char)n;
	memcpy(packet + *off, s, n);
	*off += n;
	return 0;
}

static int hello_get(const char *packet, size_t len, size_t *off, char *s, size_t ssize)
{
	size_t n;

	if (*off >= len)
		return -1;
	n = (unsigned char)packet[(*off)++];
	if (n == 0 || n >= ssize || *off + n > len)
		return -1;
	memcpy(s, packet + *off, n);
	s[n] = '\0';
	*off += n;
	return 0;
}

int csp_pack_hello_packet(char *packet, size_t size, const struct cs_hello *h)
{
	size_t off = CS_PACKET_HDR_SIZE;

	if (size < CS_PACKET_HDR_SIZE + 1)
		return -1;
	packet[0] = CS_VER;
	packet[1] = CS_HELLO;
	if (hello_put(packet, size - 1, &off, h->node) ||
	    hello_put(packet, size - 1, &off, h->loadavg1) ||
	    hello_put(packet, size - 1, &off, h->loadavg5) ||
	    hello_put(packet, size - 1, &off, h->loadavg15) ||
	    hello_put(packet, size - 1, &off, h->active))
		return -1;
	packet[off++] = 0;
	return (int)off;
}

int csp_unpack_hello_packet(const char *packet, size_t len, struct cs_hello *h)
{
	size_t off = CS_PACKET_HDR_SIZE;

	memset(h, 0, sizeof(*h));
	if (hello_get(packet, len, &off, h->node, sizeof(h->node)) ||
	    hello_get(packet, len, &off, h->loadavg1, sizeof(h->loadavg1)) ||
	    hello_get(packet, len, &off, h->loadavg5, sizeof(h->loadavg5)) ||
	    hello_get(packet, len, &off, h->loadavg15, sizeof(h->loadavg15)))
		return -1;
	/* the fifth field is optional */
	if (hello_get(packet, len, &off, h->active, sizeof(h->active)))
		strcpy(h->active, "0");
	return 0;
}

int csp_pack_dbreq_packet(char *packet, size_t size, const char *key,
			  const char *value, char type)
{
	size_t klen, vlen, off = CSP_REQ_HDR_SIZE;

	if (!key)
		return -1;
	klen = strlen(key);
	vlen = (type == CS_SET && value) ? strlen(value) : 0;
	if (klen == 0 || klen > 0xffff || vlen > 0xffff ||
	    CSP_REQ_HDR_SIZE + 2 + klen + 2 + vlen > size)
		return -1;
	packet[0] = CS_VER;
	packet[1] = CS_REQ;
	packet[2] = type;
	off += put_u16(packet + off, klen);
	memcpy(packet + off, key, klen);
	off += klen;
	if (type == CS_SET) {
		off += put_u16(packet + off, vlen);
		memcpy(packet + off, value ? value : "", vlen);
		off += vlen;
	}
	return (int)off;
}

int csp_unpack_dbreq_request(const char *packet, size_t len, char *type,
			     char *key, size_t ksize, char *value, size_t vsize)
{
	size_t klen, vlen, off = CSP_REQ_HDR_SIZE;

	if (len < CSP_REQ_HDR_SIZE + 2)
		return -1;
	*type = packet[2];
	klen = get_u16(packet + off);
	off += 2;
	if (klen == 0 || klen >= ksize || off + klen > len)
		return -1;
	memcpy(key, packet + off, klen);
	key[klen] = '\0';
	off += klen;
	value[0] = '\0';
	if (*type == CS_SET) {
		if (off + 2 > len)
			return -1;
		vlen = get_u16(packet + off);
		off += 2;
		if (vlen >= vsize || off + vlen > len)
			return -1;
		memcpy(value, packet + off, vlen);
		value[vlen] = '\0';
	}
	return 0;
}

int csp_pack_capreq_packet(char *packet, size_t size, char type, const char *data)
{
	size_t dlen = strlen(data);

	if (dlen > 0xffff || CSP_REQ_HDR_SIZE + 2 + dlen > size)
		return -1;
	packet[0] = CS_VER;
	packet[1] = CS_CAP;
	packet[2] = type;
	put_u16(packet + CSP_REQ_HDR_SIZE, dlen);
	memcpy(packet + CSP_REQ_HDR_SIZE + 2, data, dlen);
	return (int)(CSP_REQ_HDR_SIZE + 2 + dlen);
}

int csp_unpack_capreq_packet(const char *packet, size_t len, char *type,
			     char *data, size_t dsize)
{
	size_t dlen;

	if (len < CSP_REQ_HDR_SIZE + 2)
		return -1;
	*type = packet[2];
	dlen = get_u16(packet + CSP_REQ_HDR_SIZE);
	if (dlen >= dsize || CSP_REQ_HDR_SIZE + 2 + dlen > len)
		return -1;
	memcpy(data, packet + CSP_REQ_HDR_SIZE + 2, dlen);
	data[dlen] = '\0';
	return 0;
}

int csp_pack_resp_packet(char *packet, size_t size, char type, char err,
			 const char *data)
{
	size_t dlen;

	if (size < 3)
		return -1;
	packet[0] = CS_VER;
	packet[1] = type;
	packet[2] = err;
	if (type != CS_RESP_WDATA)
		return 3;
	dlen = data ? strlen(data) : 0;
	if (dlen > 0xffff)
		dlen = 0xffff;
	if (3 + 2 + dlen > size)
		dlen = size - 5;
	put_u16(packet + 3, dlen);
	memcpy(packet + 5, data ? data : "", dlen);
	return (int)(5 + dlen);
}

int csp_unpack_resp_packet(const char *packet, size_t len, char *type, char *err,
			   char *data, size_t dsize)
{
	size_t dlen;

	if (len < 3 || packet[0] != CS_VER)
		return -1;
	*type = packet[1];
	*err = packet[2];
	if (data && dsize)
		data[0] = '\0';
	if (*type != CS_RESP_WDATA)
		return 0;
	if (len < 5)
		return -1;
	dlen = get_u16(packet + 3);
	if (5 + dlen > len)
		return -1;
	if (data && dsize) {
		if (dlen >= dsize)
			dlen = dsize - 1;
		memcpy(data, packet + 5, dlen);
		data[dlen] = '\0';
	}
	return 0;
}

int csp_det_packet_type(const char *packet, size_t len, char *version, char *type)
{
	if (!packet || len < CS_PACKET_HDR_SIZE)
		return -1;
	*version = packet[0];
	*type = packet[1];
	return 0;
}
