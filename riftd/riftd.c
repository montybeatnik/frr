// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * RIFT - minimal packet exchange scaffolding.
 */
#include <zebra.h>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <sys/socket.h>
#include <unistd.h>

#include "frrevent.h"
#include "linklist.h"
#include "log.h"
#include "memory.h"
#include "vty.h"

#include "riftd/riftd.h"

#define RIFT_HELLO_MAGIC 0x52494654U
#define RIFT_HELLO_VERSION 1
#define RIFT_LIE_UDP_PORT 914

struct rift_hello_wire {
	uint32_t magic;
	uint8_t version;
	uint8_t level;
	uint16_t reserved;
	uint32_t node_id;
	uint32_t tx_seq;
} __attribute__((packed));

struct rift_peer {
	struct in_addr addr;
	uint32_t tx_count;
	uint32_t rx_count;
	uint32_t last_rx_node_id;
	uint8_t last_rx_level;
	time_t last_rx;
	bool heard;
};

struct rift_ctx {
	struct list *peers;
	struct event *t_read;
	struct event *t_hello;
	int sock;
	uint32_t local_node_id;
	uint8_t local_level;
	uint16_t hello_interval;
	uint32_t tx_seq;
};

extern struct event_loop *master;

static struct rift_ctx rift = {
	.peers = NULL,
	.t_read = NULL,
	.t_hello = NULL,
	.sock = -1,
	.local_node_id = 1,
	.local_level = 0,
	.hello_interval = 1,
	.tx_seq = 0,
};

static struct rift_peer *rift_peer_lookup(struct in_addr addr)
{
	struct listnode *node;
	struct rift_peer *peer;

	for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
		if (peer->addr.s_addr == addr.s_addr)
			return peer;
	}

	return NULL;
}

static int rift_socket_open(void)
{
	struct sockaddr_in sin = {};
	int val = 1;
	int flags;

	rift.sock = socket(AF_INET, SOCK_DGRAM, 0);
	if (rift.sock < 0)
		return -1;

	setsockopt(rift.sock, SOL_SOCKET, SO_REUSEADDR, &val, sizeof(val));

	flags = fcntl(rift.sock, F_GETFL, 0);
	if (flags < 0 || fcntl(rift.sock, F_SETFL, flags | O_NONBLOCK) < 0) {
		close(rift.sock);
		rift.sock = -1;
		return -1;
	}

	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_ANY);
	sin.sin_port = htons(RIFT_LIE_UDP_PORT);

	if (bind(rift.sock, (struct sockaddr *)&sin, sizeof(sin)) < 0) {
		close(rift.sock);
		rift.sock = -1;
		return -1;
	}

	return 0;
}

static int rift_send_hello_to(struct rift_peer *peer)
{
	struct sockaddr_in dst = {};
	struct rift_hello_wire pkt = {
		.magic = htonl(RIFT_HELLO_MAGIC),
		.version = RIFT_HELLO_VERSION,
		.level = rift.local_level,
		.reserved = 0,
		.node_id = htonl(rift.local_node_id),
		.tx_seq = htonl(++rift.tx_seq),
	};
	ssize_t rv;

	dst.sin_family = AF_INET;
	dst.sin_addr = peer->addr;
	dst.sin_port = htons(RIFT_LIE_UDP_PORT);

	rv = sendto(rift.sock, &pkt, sizeof(pkt), 0, (struct sockaddr *)&dst,
		    sizeof(dst));
	if (rv == (ssize_t)sizeof(pkt)) {
		peer->tx_count++;
		return 0;
	}

	return -1;
}

static void rift_hello_timer(struct event *thread)
{
	(void)thread;
	struct listnode *node;
	struct rift_peer *peer;

	if (rift.sock >= 0) {
		for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer))
			(void)rift_send_hello_to(peer);
	}

	event_add_timer(master, rift_hello_timer, NULL, rift.hello_interval,
			&rift.t_hello);
}

static void rift_rx_read(struct event *thread)
{
	(void)thread;
	while (true) {
		struct sockaddr_in src = {};
		socklen_t srclen = sizeof(src);
		struct rift_hello_wire pkt;
		ssize_t nread;
		struct rift_peer *peer;

		nread = recvfrom(rift.sock, &pkt, sizeof(pkt), 0,
				 (struct sockaddr *)&src, &srclen);
		if (nread < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			break;
		}

		if (nread != (ssize_t)sizeof(pkt))
			continue;

		if (ntohl(pkt.magic) != RIFT_HELLO_MAGIC ||
		    pkt.version != RIFT_HELLO_VERSION)
			continue;

		peer = rift_peer_lookup(src.sin_addr);
		if (!peer)
			continue;

		peer->rx_count++;
		peer->last_rx_node_id = ntohl(pkt.node_id);
		peer->last_rx_level = pkt.level;
		peer->last_rx = time(NULL);
		peer->heard = true;
	}

	event_add_read(master, rift_rx_read, NULL, rift.sock, &rift.t_read);
}

void rift_protocol_init(void)
{
	if (!rift.peers)
		rift.peers = list_new();

	if (rift_socket_open() < 0) {
		zlog_warn("RIFT UDP socket bind to port %u failed: %s",
			  RIFT_LIE_UDP_PORT, safe_strerror(errno));
		return;
	}

	event_add_read(master, rift_rx_read, NULL, rift.sock, &rift.t_read);
	event_add_timer(master, rift_hello_timer, NULL, rift.hello_interval,
			&rift.t_hello);
}

void rift_protocol_finish(void)
{
	struct listnode *node;
	struct listnode *next;
	struct rift_peer *peer;

	event_cancel(&rift.t_read);
	event_cancel(&rift.t_hello);

	if (rift.sock >= 0) {
		close(rift.sock);
		rift.sock = -1;
	}

	if (!rift.peers)
		return;

	for (ALL_LIST_ELEMENTS(rift.peers, node, next, peer))
		XFREE(MTYPE_TMP, peer);
	list_delete(&rift.peers);
}

void rift_set_local_node_id(uint32_t node_id)
{
	rift.local_node_id = node_id;
}

void rift_set_local_level(uint8_t level)
{
	rift.local_level = level;
}

void rift_set_hello_interval(uint16_t interval)
{
	rift.hello_interval = interval;
}

int rift_peer_set(struct in_addr addr, bool present)
{
	struct rift_peer *peer;

	peer = rift_peer_lookup(addr);
	if (present) {
		if (peer)
			return 0;

		peer = XCALLOC(MTYPE_TMP, sizeof(*peer));
		peer->addr = addr;
		listnode_add(rift.peers, peer);
		return 0;
	}

	if (!peer)
		return 0;

	listnode_delete(rift.peers, peer);
	XFREE(MTYPE_TMP, peer);
	return 0;
}

void rift_show_status(struct vty *vty)
{
	size_t peers = rift.peers ? listcount(rift.peers) : 0;

	vty_out(vty, "RIFT status\n");
	vty_out(vty, "  local-node-id: %" PRIu32 "\n", rift.local_node_id);
	vty_out(vty, "  local-level: %u\n", rift.local_level);
	vty_out(vty, "  hello-interval: %u\n", rift.hello_interval);
	vty_out(vty, "  lie-udp-port: %u\n", RIFT_LIE_UDP_PORT);
	vty_out(vty, "  udp-socket: %s\n", rift.sock >= 0 ? "up" : "down");
	vty_out(vty, "  configured-peers: %zu\n", peers);
}

void rift_show_neighbors(struct vty *vty)
{
	struct listnode *node;
	struct rift_peer *peer;
	time_t now = time(NULL);
	char addr[INET_ADDRSTRLEN];

	if (!rift.peers || listcount(rift.peers) == 0) {
		vty_out(vty, "No RIFT peers configured.\n");
		return;
	}

	vty_out(vty,
		"%-16s %-8s %-8s %-8s %-10s %-10s\n",
		"Peer", "State", "Tx", "Rx", "NodeID", "Level");
	for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
		inet_ntop(AF_INET, &peer->addr, addr, sizeof(addr));
		vty_out(vty, "%-16s %-8s %-8" PRIu32 " %-8" PRIu32 " %-10" PRIu32
		       " %-10u",
			addr, peer->heard ? "Up" : "Down", peer->tx_count,
			peer->rx_count, peer->last_rx_node_id,
			peer->last_rx_level);

		if (peer->heard)
			vty_out(vty, " last-heard=%lds ago\n",
				(long)(now - peer->last_rx));
		else
			vty_out(vty, "\n");
	}
}
