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

#include "riftd/rift_logic.h"
#include "riftd/rift_tie.h"
#include "riftd/riftd.h"

#define RIFT_HELLO_MAGIC 0x52494654U
#define RIFT_HELLO_VERSION 1
#define RIFT_LIE_UDP_PORT 914
#define RIFT_TIE_MAGIC 0x52465454U
#define RIFT_TIE_VERSION 1

struct rift_hello_wire {
	uint32_t magic;
	uint8_t version;
	uint8_t level;
	uint16_t reserved;
	uint32_t node_id;
	uint32_t tx_seq;
} __attribute__((packed));

struct rift_tie_wire {
	uint32_t magic;
	uint8_t version;
	uint8_t tie_type;
	uint16_t level;
	uint32_t originator;
	uint32_t tie_nr;
	uint32_t seq;
	uint32_t lifetime;
} __attribute__((packed));

struct rift_peer {
	struct in_addr addr;
	uint32_t tx_count;
	uint32_t rx_count;
	uint32_t rx_replay_drop_count;
	uint32_t rx_invalid_level_drop_count;
	uint32_t valid_rx_streak;
	uint32_t tie_tx_count;
	uint32_t tie_rx_count;
	uint32_t tie_rx_ignored_count;
	uint32_t last_rx_node_id;
	uint32_t last_rx_seq;
	uint8_t last_rx_level;
	enum rift_neighbor_direction direction;
	enum rift_lie_state lie_state;
	enum rift_lie_transition_reason last_lie_reason;
	time_t last_rx;
	time_t up_since;
	time_t lie_state_since;
	uint32_t lie_state_changes;
	uint32_t state_changes;
	bool is_up;
};

struct rift_ctx {
	struct list *peers;
	struct event *t_read;
	struct event *t_hello;
	int sock;
	uint32_t local_node_id;
	uint8_t local_level;
	uint8_t leaf_level;
	bool leaf_2_leaf_ok;
	uint16_t hello_interval;
	uint16_t hold_time;
	uint32_t tx_seq;
	uint32_t self_tie_seq;
	struct rift_tie_db tie_db;
	uint32_t tie_flood_tx_count;
	uint32_t tie_flood_rx_count;
};

extern struct event_loop *master;

static struct rift_ctx rift = {
	.peers = NULL,
	.t_read = NULL,
	.t_hello = NULL,
	.sock = -1,
	.local_node_id = 1,
	.local_level = 0,
	.leaf_level = 0,
	.leaf_2_leaf_ok = false,
	.hello_interval = 1,
	.hold_time = 3,
	.tx_seq = 0,
	.self_tie_seq = 0,
};

static int rift_send_tie_to(const struct rift_tie *tie, struct rift_peer *peer);
static void rift_flood_tie_northbound(const struct rift_tie *tie,
				      const struct rift_peer *except_peer);

static void rift_peer_set_state(struct rift_peer *peer, bool up)
{
	if (peer->is_up == up)
		return;

	peer->is_up = up;
	peer->state_changes++;
	if (up)
		peer->up_since = time(NULL);
}

static void
rift_peer_set_lie_state(struct rift_peer *peer, enum rift_lie_state new_state,
			enum rift_lie_transition_reason reason)
{
	if (peer->lie_state == new_state)
		return;

	peer->lie_state = new_state;
	peer->last_lie_reason = reason;
	peer->lie_state_since = time(NULL);
	peer->lie_state_changes++;

	rift_peer_set_state(peer, new_state == RIFT_LIE_THREE_WAY);
}

static void rift_tie_self_update(void)
{
	/* RFC 9692 Section 6.3.4:
	 * maintain a monotonically increasing sequence for self-originated TIEs.
	 */
	struct rift_tie tie = {
		.key =
			{
				.originator = rift.local_node_id,
				.type = RIFT_TIE_TYPE_NODE,
				.tie_nr = 0,
			},
		.seq = ++rift.self_tie_seq,
		.lifetime = 1800,
		.level = rift.local_level,
		.self_originated = true,
		.updated_at = time(NULL),
	};
	enum rift_tie_update_action action;

	(void)rift_tie_db_upsert(&rift.tie_db, &tie, &action);
	if (action != RIFT_TIE_ACT_IGNORE)
		rift_flood_tie_northbound(&tie, NULL);
}

static void rift_tie_remote_update(uint32_t node_id, uint8_t level, uint32_t seq,
				   const struct rift_peer *source_peer)
{
	/* RFC 9692 Sections 6.3.1 and 6.3.4:
	 * each accepted neighbor advertisement is represented as a node-TIE
	 * snapshot keyed by (originator, type, tie-nr) and sequenced by TIE-ID.
	 */
	struct rift_tie tie = {
		.key =
			{
				.originator = node_id,
				.type = RIFT_TIE_TYPE_NODE,
				.tie_nr = 0,
			},
		.seq = seq,
		.lifetime = (uint32_t)rift.hold_time * 3,
		.level = level,
		.self_originated = false,
		.updated_at = time(NULL),
	};
	enum rift_tie_update_action action;

	(void)rift_tie_db_upsert(&rift.tie_db, &tie, &action);
	if (action != RIFT_TIE_ACT_IGNORE)
		rift_flood_tie_northbound(&tie, source_peer);
}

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

static int rift_send_tie_to(const struct rift_tie *tie, struct rift_peer *peer)
{
	struct sockaddr_in dst = {};
	struct rift_tie_wire pkt = {
		.magic = htonl(RIFT_TIE_MAGIC),
		.version = RIFT_TIE_VERSION,
		.tie_type = (uint8_t)tie->key.type,
		.level = htons(tie->level),
		.originator = htonl(tie->key.originator),
		.tie_nr = htonl(tie->key.tie_nr),
		.seq = htonl(tie->seq),
		.lifetime = htonl(tie->lifetime),
	};
	ssize_t rv;

	dst.sin_family = AF_INET;
	dst.sin_addr = peer->addr;
	dst.sin_port = htons(RIFT_LIE_UDP_PORT);

	rv = sendto(rift.sock, &pkt, sizeof(pkt), 0, (struct sockaddr *)&dst,
		    sizeof(dst));
	if (rv == (ssize_t)sizeof(pkt)) {
		peer->tie_tx_count++;
		rift.tie_flood_tx_count++;
		return 0;
	}

	return -1;
}

static void rift_flood_tie_northbound(const struct rift_tie *tie,
				      const struct rift_peer *except_peer)
{
	struct listnode *node;
	struct rift_peer *peer;

	if (rift.sock < 0)
		return;

	for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
		if (except_peer && peer == except_peer)
			continue;
		if (!rift_should_flood_tie_to_neighbor(peer->direction, peer->is_up))
			continue;
		(void)rift_send_tie_to(tie, peer);
	}
}

static void rift_hello_timer(struct event *thread)
{
	(void)thread;
	struct listnode *node;
	struct rift_peer *peer;
	time_t now = time(NULL);

	if (rift.sock >= 0) {
		for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
			if (rift_should_age_out(peer->is_up, peer->last_rx, now,
						rift.hold_time)) {
				peer->valid_rx_streak = 0;
				rift_peer_set_lie_state(
					peer, RIFT_LIE_ONE_WAY,
					RIFT_LIE_REASON_HOLD_EXPIRED);
			}
			(void)rift_send_hello_to(peer);
		}
	}
	(void)rift_tie_db_expire(&rift.tie_db, now);

	event_add_timer(master, rift_hello_timer, NULL, rift.hello_interval,
			&rift.t_hello);
}

static void rift_rx_read(struct event *thread)
{
	(void)thread;
	while (true) {
		struct sockaddr_in src = {};
		socklen_t srclen = sizeof(src);
		uint8_t buf[128];
		ssize_t nread;
		struct rift_peer *peer;
		uint32_t magic;

		nread = recvfrom(rift.sock, buf, sizeof(buf), 0,
				 (struct sockaddr *)&src, &srclen);
		if (nread < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			break;
		}

		if ((size_t)nread < sizeof(uint32_t))
			continue;

		memcpy(&magic, buf, sizeof(magic));
		magic = ntohl(magic);

		peer = rift_peer_lookup(src.sin_addr);
		if (!peer)
			continue;

		if (magic == RIFT_HELLO_MAGIC) {
			struct rift_hello_wire pkt;
			uint32_t rx_seq;

			if (nread != (ssize_t)sizeof(pkt))
				continue;

			memcpy(&pkt, buf, sizeof(pkt));
			if (pkt.version != RIFT_HELLO_VERSION)
				continue;

			rx_seq = ntohl(pkt.tx_seq);
			if (rift_should_drop_replay(peer->rx_count, peer->last_rx_seq,
						    rx_seq)) {
				peer->rx_replay_drop_count++;
				continue;
			}
			/* RFC 9692 Section 6.1 ("minimally valid" LIE condition 6):
			 * adjacency depends on compatible levels.
			 */
			if (!rift_is_valid_level_adjacency(
				    rift.local_level, pkt.level, rift.leaf_level,
				    rift.leaf_2_leaf_ok)) {
				peer->rx_invalid_level_drop_count++;
				continue;
			}

			peer->rx_count++;
			peer->last_rx_node_id = ntohl(pkt.node_id);
			peer->last_rx_level = pkt.level;
			peer->last_rx_seq = rx_seq;
			peer->direction = rift_neighbor_direction_from_levels(
				rift.local_level, peer->last_rx_level);
			rift_tie_remote_update(peer->last_rx_node_id, peer->last_rx_level,
					       peer->last_rx_seq, peer);
			peer->last_rx = time(NULL);
			peer->valid_rx_streak++;
			/* RFC 9692 Section 6.2.1 LIE FSM scaffolding:
			 * drive OneWay/TwoWay/ThreeWay progression from consecutive
			 * valid hellos until full FSM procedures are implemented.
			 */
			rift_peer_set_lie_state(peer,
					rift_lie_state_for_valid_rx(peer->valid_rx_streak),
					RIFT_LIE_REASON_VALID_HELLO);
			continue;
		}

		if (magic == RIFT_TIE_MAGIC) {
			struct rift_tie_wire pkt;
			struct rift_tie tie;
			enum rift_tie_update_action action;

			if (nread != (ssize_t)sizeof(pkt))
				continue;

			memcpy(&pkt, buf, sizeof(pkt));
			if (pkt.version != RIFT_TIE_VERSION)
				continue;

			tie.key.originator = ntohl(pkt.originator);
			tie.key.type = pkt.tie_type;
			tie.key.tie_nr = ntohl(pkt.tie_nr);
			tie.seq = ntohl(pkt.seq);
			tie.lifetime = ntohl(pkt.lifetime);
			tie.level = ntohs(pkt.level);
			tie.self_originated = false;
			tie.updated_at = time(NULL);

			peer->tie_rx_count++;
			rift.tie_flood_rx_count++;

			(void)rift_tie_db_upsert(&rift.tie_db, &tie, &action);
			if (action == RIFT_TIE_ACT_IGNORE) {
				peer->tie_rx_ignored_count++;
				continue;
			}

			/* RFC 9692 Section 6.3.1 northbound flooding rule:
			 * accepted TIEs are propagated northbound.
			 */
			rift_flood_tie_northbound(&tie, peer);
			continue;
		}
	}

	event_add_read(master, rift_rx_read, NULL, rift.sock, &rift.t_read);
}

void rift_protocol_init(void)
{
	if (!rift.peers)
		rift.peers = list_new();
	rift_tie_db_init(&rift.tie_db);
	rift_tie_self_update();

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
	rift_tie_db_finish(&rift.tie_db);
}

void rift_set_local_node_id(uint32_t node_id)
{
	rift.local_node_id = node_id;
	rift_tie_self_update();
}

void rift_set_local_level(uint8_t level)
{
	rift.local_level = level;
	rift_tie_self_update();
}

void rift_set_leaf_level(uint8_t level)
{
	rift.leaf_level = level;
}

void rift_set_hello_interval(uint16_t interval)
{
	rift.hello_interval = interval;
}

void rift_set_hold_time(uint16_t hold_time)
{
	rift.hold_time = hold_time;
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
		peer->direction = RIFT_DIR_INVALID;
		peer->lie_state = RIFT_LIE_ONE_WAY;
		peer->last_lie_reason = RIFT_LIE_REASON_NONE;
		peer->lie_state_since = time(NULL);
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
	vty_out(vty, "  leaf-level: %u\n", rift.leaf_level);
	vty_out(vty, "  hello-interval: %u\n", rift.hello_interval);
	vty_out(vty, "  hold-time: %u\n", rift.hold_time);
	vty_out(vty, "  lie-udp-port: %u\n", RIFT_LIE_UDP_PORT);
	vty_out(vty, "  udp-socket: %s\n", rift.sock >= 0 ? "up" : "down");
	vty_out(vty, "  configured-peers: %zu\n", peers);
	vty_out(vty, "  tie-db-entries: %zu\n", rift_tie_db_count(&rift.tie_db));
	vty_out(vty, "  tie-db-expired: %" PRIu32 "\n", rift.tie_db.expire_count);
	vty_out(vty, "  tie-flood tx/rx: %" PRIu32 "/%" PRIu32 "\n",
		rift.tie_flood_tx_count, rift.tie_flood_rx_count);
}

void rift_show_neighbors(struct vty *vty)
{
	struct listnode *node;
	struct rift_peer *peer;
	time_t now = time(NULL);
	char addr[INET_ADDRSTRLEN];
	const char *dir;

	if (!rift.peers || listcount(rift.peers) == 0) {
		vty_out(vty, "No RIFT peers configured.\n");
		return;
	}

	vty_out(vty, "%-16s %-10s %-8s %-8s %-8s %-10s %-10s %-10s\n",
		"Peer", "LIEState", "Adj", "Tx", "Rx", "NodeID", "Level",
		"Direction");
	for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
		inet_ntop(AF_INET, &peer->addr, addr, sizeof(addr));
		switch (peer->direction) {
		case RIFT_DIR_NORTHBOUND:
			dir = "Northbound";
			break;
		case RIFT_DIR_SOUTHBOUND:
			dir = "Southbound";
			break;
		case RIFT_DIR_EAST_WEST:
			dir = "EastWest";
			break;
		default:
			dir = "-";
			break;
		}

		vty_out(vty,
			"%-16s %-10s %-8s %-8" PRIu32 " %-8" PRIu32 " %-10" PRIu32
			" %-10u %-10s",
			addr, rift_lie_state_name(peer->lie_state),
			peer->is_up ? "Up" : "Down", peer->tx_count, peer->rx_count,
			peer->last_rx_node_id, peer->last_rx_level, dir);

		if (peer->is_up)
			vty_out(vty, " last-heard=%lds ago\n",
				(long)(now - peer->last_rx));
		else
			vty_out(vty, "\n");
	}
}

void rift_show_neighbors_detail(struct vty *vty)
{
	struct listnode *node;
	struct rift_peer *peer;
	time_t now = time(NULL);
	char addr[INET_ADDRSTRLEN];

	if (!rift.peers || listcount(rift.peers) == 0) {
		vty_out(vty, "No RIFT peers configured.\n");
		return;
	}

	for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
		inet_ntop(AF_INET, &peer->addr, addr, sizeof(addr));
		vty_out(vty, "Peer %s\n", addr);
		vty_out(vty, "  state: %s\n", peer->is_up ? "Up" : "Down");
		vty_out(vty, "  lie-state: %s\n",
			rift_lie_state_name(peer->lie_state));
		vty_out(vty, "  lie-state-reason: %s\n",
			rift_lie_reason_name(peer->last_lie_reason));
		vty_out(vty, "  lie-state-changes: %" PRIu32 "\n",
			peer->lie_state_changes);
		vty_out(vty, "  tx-count: %" PRIu32 "\n", peer->tx_count);
		vty_out(vty, "  rx-count: %" PRIu32 "\n", peer->rx_count);
		vty_out(vty, "  tie-tx-count: %" PRIu32 "\n", peer->tie_tx_count);
		vty_out(vty, "  tie-rx-count: %" PRIu32 "\n", peer->tie_rx_count);
		vty_out(vty, "  tie-rx-ignored: %" PRIu32 "\n",
			peer->tie_rx_ignored_count);
		vty_out(vty, "  rx-replay-drops: %" PRIu32 "\n",
			peer->rx_replay_drop_count);
		vty_out(vty, "  rx-invalid-level-drops: %" PRIu32 "\n",
			peer->rx_invalid_level_drop_count);
		vty_out(vty, "  rx-valid-streak: %" PRIu32 "\n",
			peer->valid_rx_streak);
		vty_out(vty, "  state-changes: %" PRIu32 "\n",
			peer->state_changes);
		vty_out(vty, "  remote-node-id: %" PRIu32 "\n",
			peer->last_rx_node_id);
		vty_out(vty, "  remote-level: %u\n", peer->last_rx_level);
		vty_out(vty, "  last-rx-seq: %" PRIu32 "\n", peer->last_rx_seq);
		if (peer->last_rx > 0)
			vty_out(vty, "  last-heard: %lds ago\n",
				(long)(now - peer->last_rx));
		if (peer->is_up && peer->up_since > 0)
			vty_out(vty, "  up-for: %lds\n",
				(long)(now - peer->up_since));
		if (peer->lie_state_since > 0)
			vty_out(vty, "  lie-state-for: %lds\n",
				(long)(now - peer->lie_state_since));
		vty_out(vty, "!\n");
	}
}

void rift_show_tie_db(struct vty *vty, bool detail)
{
	rift_tie_db_show(vty, &rift.tie_db, detail);
}
