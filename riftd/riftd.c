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
#include "prefix.h"
#include "vty.h"
#include "zclient.h"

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

struct rift_tie_prefix_wire {
	uint32_t magic;
	uint8_t version;
	uint8_t tie_type;
	uint16_t level;
	uint32_t originator;
	uint32_t tie_nr;
	uint32_t seq;
	uint32_t lifetime;
	uint32_t prefix;
	uint8_t prefixlen;
	uint8_t reserved0;
	uint16_t reserved1;
	uint32_t metric;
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
	bool dynamic;
	bool is_up;
};

struct rift_local_prefix {
	struct prefix_ipv4 p;
	uint32_t metric;
	uint32_t seq;
};

struct rift_route {
	struct prefix_ipv4 p;
	uint32_t metric;
	uint32_t originator;
	enum rift_neighbor_direction source_direction;
	bool self_originated;
	time_t updated_at;
};

struct rift_fib_route {
	struct prefix_ipv4 p;
	uint32_t metric;
	uint16_t nexthop_num;
	struct in_addr nexthops[MULTIPATH_NUM];
};

struct rift_node_name {
	uint32_t node_id;
	char name[64];
};

struct rift_sb_adv {
	struct in_addr peer_addr;
	struct rift_tie_key tie_key;
};

struct rift_ctx {
	struct list *peers;
	struct list *local_prefixes;
	struct list *routes;
	struct list *fib_routes;
	struct list *node_names;
	struct list *sb_adv;
	struct event *t_read;
	struct event *t_hello;
	struct event *t_recompute;
	int sock;
	uint32_t local_node_id;
	uint8_t local_level;
	uint8_t leaf_level;
	bool leaf_2_leaf_ok;
	uint16_t hello_interval;
	uint16_t hold_time;
	uint32_t recompute_delay_ms;
	bool withdraw_on_peer_down;
	bool ztp_enabled;
	uint16_t ztp_max_dynamic_peers;
	uint32_t tx_seq;
	uint32_t self_tie_seq;
	struct rift_tie_db tie_db;
	uint32_t tie_flood_tx_count;
	uint32_t tie_flood_rx_count;
};

extern struct event_loop *master;
extern struct zebra_privs_t rift_privs;

static struct zclient *rift_zclient;

static struct rift_ctx rift = {
	.peers = NULL,
	.node_names = NULL,
	.sb_adv = NULL,
	.t_read = NULL,
	.t_hello = NULL,
	.t_recompute = NULL,
	.sock = -1,
	.local_node_id = 1,
	.local_level = 0,
	.leaf_level = 0,
	.leaf_2_leaf_ok = false,
	.hello_interval = 1,
	.hold_time = 3,
	.recompute_delay_ms = 0,
	.withdraw_on_peer_down = true,
	.ztp_enabled = false,
	.ztp_max_dynamic_peers = 64,
	.tx_seq = 0,
	.self_tie_seq = 0,
};

static int rift_send_tie_to(const struct rift_tie *tie, struct rift_peer *peer);
static void rift_flood_tie_northbound(const struct rift_tie *tie,
				      const struct rift_peer *except_peer);
static void rift_flood_tie_southbound(const struct rift_tie *tie,
				      const struct rift_peer *except_peer);
static void rift_flood_prefix_tie_directional(const struct rift_tie *tie,
					      const struct rift_peer *source_peer);
static void rift_reconcile_learned_prefix_ties_southbound(void);
static void rift_purge_peer_learned_ties(const struct rift_peer *peer);
static void rift_purge_southbound_adv_peer(struct in_addr peer_addr);
static void rift_replay_prefix_ties_to_peer(struct rift_peer *peer);
static bool rift_prefix_is_covered_by_local_aggregate(const struct rift_tie *tie);
static void rift_routes_recompute(void);
static void rift_zebra_sync_routes(void);
static void rift_tie_self_update(void);
static void rift_local_prefixes_reoriginate(void);

static struct rift_node_name *rift_node_name_lookup(uint32_t node_id)
{
	struct listnode *node;
	struct rift_node_name *entry;

	if (!rift.node_names)
		return NULL;

	for (ALL_LIST_ELEMENTS_RO(rift.node_names, node, entry)) {
		if (entry->node_id == node_id)
			return entry;
	}

	return NULL;
}

static const char *rift_role_suffix_for_level(uint8_t level)
{
	return (level == rift.leaf_level) ? "_leaf" : "_spine";
}

static const char *rift_node_name_display(uint32_t node_id, uint8_t level,
					  char *buf, size_t buflen)
{
	const struct rift_node_name *entry;
	const char *suffix;

	if (!buf || buflen == 0)
		return "-";
	if (node_id == 0)
		return "-";

	entry = rift_node_name_lookup(node_id);
	if (!entry)
		return "-";

	suffix = rift_role_suffix_for_level(level);
	snprintf(buf, buflen, "%s%s", entry->name, suffix);
	return buf;
}

static const char *rift_neighbor_name_display(const struct rift_peer *peer,
					      char *buf, size_t buflen)
{
	if (!peer)
		return "-";
	return rift_node_name_display(peer->last_rx_node_id, peer->last_rx_level,
				      buf, buflen);
}

static const char *rift_tie_origin_name_display(uint32_t originator, uint8_t level,
						char *buf, size_t buflen,
						void *arg)
{
	(void)arg;
	return rift_node_name_display(originator, level, buf, buflen);
}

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
	bool was_up = peer->is_up;

	if (peer->lie_state == new_state)
		return;

	peer->lie_state = new_state;
	peer->last_lie_reason = reason;
	peer->lie_state_since = time(NULL);
	peer->lie_state_changes++;

	rift_peer_set_state(peer, new_state == RIFT_LIE_THREE_WAY);
	/* If adjacency just became usable, re-originate self TIEs so any
	 * previously configured data (e.g. prefixes loaded at startup) is
	 * flooded to the now-up neighbor.
	 */
	if (!was_up && peer->is_up) {
		rift_tie_self_update();
		rift_local_prefixes_reoriginate();
		rift_replay_prefix_ties_to_peer(peer);
	}
	if (was_up && !peer->is_up) {
		rift_purge_southbound_adv_peer(peer->addr);
		if (rift.withdraw_on_peer_down)
			rift_purge_peer_learned_ties(peer);
	}
	rift_zebra_sync_routes();
}

static uint32_t rift_prefix_tie_nr(const struct prefix_ipv4 *p)
{
	uint32_t addr = ntohl(p->prefix.s_addr);

	return addr ^ ((uint32_t)p->prefixlen * 2654435761U);
}

static struct rift_local_prefix *
rift_local_prefix_lookup(const struct prefix_ipv4 *p)
{
	struct listnode *node;
	struct rift_local_prefix *lp;

	for (ALL_LIST_ELEMENTS_RO(rift.local_prefixes, node, lp)) {
		if (lp->p.prefixlen == p->prefixlen &&
		    lp->p.prefix.s_addr == p->prefix.s_addr)
			return lp;
	}

	return NULL;
}

static bool rift_pick_route_nexthop(uint32_t originator, struct in_addr *nexthop)
{
	struct listnode *node;
	struct rift_peer *peer;

	/* Prefer the directly attached southbound neighbor that originated
	 * this prefix (spine installing child routes).
	 */
	for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
		if (!peer->is_up)
			continue;
		if (peer->direction != RIFT_DIR_SOUTHBOUND)
			continue;
		if (peer->last_rx_node_id != originator)
			continue;
		*nexthop = peer->addr;
		return true;
	}

	/* Otherwise, use an available northbound parent as fallback
	 * (leaf installing non-local routes).
	 */
	for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
		if (!peer->is_up)
			continue;
		if (peer->direction != RIFT_DIR_NORTHBOUND)
			continue;
		*nexthop = peer->addr;
		return true;
	}

	return false;
}

static bool rift_prefix_equal(const struct prefix_ipv4 *a, const struct prefix_ipv4 *b)
{
	return a->prefixlen == b->prefixlen && a->prefix.s_addr == b->prefix.s_addr;
}

static struct rift_fib_route *rift_fib_lookup_prefix(const struct prefix_ipv4 *p)
{
	struct listnode *node;
	struct rift_fib_route *fib;

	if (!rift.fib_routes)
		return NULL;

	for (ALL_LIST_ELEMENTS_RO(rift.fib_routes, node, fib)) {
		if (rift_prefix_equal(&fib->p, p))
			return fib;
	}

	return NULL;
}

static void rift_fib_routes_clear(void)
{
	struct listnode *node;
	struct listnode *next;
	struct rift_fib_route *fib;

	if (!rift.fib_routes)
		return;

	for (ALL_LIST_ELEMENTS(rift.fib_routes, node, next, fib)) {
		list_delete_node(rift.fib_routes, node);
		XFREE(MTYPE_TMP, fib);
	}
}

static void rift_zebra_send_route(const struct prefix_ipv4 *p, uint32_t metric,
				  const struct in_addr *nexthops,
				  uint16_t nexthop_num, uint8_t cmd)
{
	struct zapi_route api = {};
	uint16_t i;

	if (!rift_zclient)
		return;
	if (nexthop_num == 0 || nexthop_num > MULTIPATH_NUM)
		return;

	zapi_route_init(&api);
	api.vrf_id = VRF_DEFAULT;
	api.type = ZEBRA_ROUTE_RIFT;
	api.safi = SAFI_UNICAST;
	api.prefix.family = AF_INET;
	api.prefix.prefixlen = p->prefixlen;
	api.prefix.u.prefix4 = p->prefix;
	SET_FLAG(api.message, ZAPI_MESSAGE_NEXTHOP);
	SET_FLAG(api.message, ZAPI_MESSAGE_DISTANCE);
	SET_FLAG(api.message, ZAPI_MESSAGE_METRIC);
	api.distance = 115;
	api.metric = metric;
	api.nexthop_num = nexthop_num;
	for (i = 0; i < nexthop_num; i++) {
		struct zapi_nexthop *api_nh = &api.nexthops[i];

		zapi_nexthop_init(api_nh);
		api_nh->vrf_id = VRF_DEFAULT;
		api_nh->type = NEXTHOP_TYPE_IPV4;
		api_nh->gate.ipv4 = nexthops[i];
	}

	(void)zclient_route_send(cmd, rift_zclient, &api);
}

static void rift_zebra_sync_routes(void)
{
	struct listnode *node;
	struct rift_fib_route *fib;
	struct rift_route *route;

	if (!rift_zclient || !rift.fib_routes || !rift.routes)
		return;

	for (ALL_LIST_ELEMENTS_RO(rift.fib_routes, node, fib))
		rift_zebra_send_route(&fib->p, 0, fib->nexthops, fib->nexthop_num,
				      ZEBRA_ROUTE_DELETE);
	rift_fib_routes_clear();

	for (ALL_LIST_ELEMENTS_RO(rift.routes, node, route)) {
		struct rift_fib_route *new_fib;
		struct listnode *rnode;
		struct rift_route *candidate;
		struct in_addr nexthop = {};
		enum rift_neighbor_direction preferred_plane;
		uint32_t best_metric = UINT32_MAX;
		uint16_t nh_count = 0;
		uint16_t i;
		bool has_best = false;
		bool has_southbound = false;
		bool has_preferred = false;

		if (route->self_originated || rift_fib_lookup_prefix(&route->p))
			continue;

		for (ALL_LIST_ELEMENTS_RO(rift.routes, rnode, candidate)) {
			if (candidate->self_originated)
				continue;
			if (!rift_prefix_equal(&candidate->p, &route->p))
				continue;
			if (candidate->source_direction == RIFT_DIR_SOUTHBOUND)
				has_southbound = true;
			if (!rift_pick_route_nexthop(candidate->originator, &nexthop))
				continue;
			has_best = true;
		}
		if (!has_best)
			continue;
		preferred_plane = rift_preferred_route_plane(
			rift.local_level, rift.leaf_level, has_southbound);

		for (ALL_LIST_ELEMENTS_RO(rift.routes, rnode, candidate)) {
			if (candidate->self_originated)
				continue;
			if (!rift_prefix_equal(&candidate->p, &route->p))
				continue;
			if (candidate->source_direction != preferred_plane)
				continue;
			if (!rift_pick_route_nexthop(candidate->originator, &nexthop))
				continue;
			if (candidate->metric < best_metric)
				best_metric = candidate->metric;
			has_preferred = true;
		}

		new_fib = XCALLOC(MTYPE_TMP, sizeof(*new_fib));
		new_fib->p = route->p;
		new_fib->metric = best_metric;

		/* Plane fallback:
		 * if no candidate exists in the preferred plane, use any
		 * reachable candidate with the best metric.
		 */
		if (!has_preferred) {
			for (ALL_LIST_ELEMENTS_RO(rift.routes, rnode, candidate)) {
				bool duplicate = false;

				if (candidate->self_originated)
					continue;
				if (!rift_prefix_equal(&candidate->p, &route->p))
					continue;
				if (!rift_pick_route_nexthop(candidate->originator, &nexthop))
					continue;
				if (candidate->metric < best_metric)
					best_metric = candidate->metric;
			}

			new_fib->metric = best_metric;
		}

		for (ALL_LIST_ELEMENTS_RO(rift.routes, rnode, candidate)) {
			bool duplicate = false;

			if (candidate->self_originated || candidate->metric != best_metric)
				continue;
			if (!rift_prefix_equal(&candidate->p, &route->p))
				continue;
			if (has_preferred &&
			    candidate->source_direction != preferred_plane)
				continue;
			if (!rift_pick_route_nexthop(candidate->originator, &nexthop))
				continue;
			for (i = 0; i < nh_count; i++) {
				if (new_fib->nexthops[i].s_addr == nexthop.s_addr) {
					duplicate = true;
					break;
				}
			}
			if (duplicate)
				continue;
			if (nh_count >= MULTIPATH_NUM)
				break;
			new_fib->nexthops[nh_count++] = nexthop;
		}
		if (nh_count == 0) {
			XFREE(MTYPE_TMP, new_fib);
			continue;
		}
		new_fib->nexthop_num = nh_count;
		rift_zebra_send_route(&new_fib->p, new_fib->metric, new_fib->nexthops,
				      new_fib->nexthop_num, ZEBRA_ROUTE_ADD);
		listnode_add(rift.fib_routes, new_fib);
	}
}

static int rift_route_recompute_cb(const struct rift_tie *tie, void *arg)
{
	struct list *routes = arg;
	struct rift_route *route;
	struct listnode *node;
	struct prefix_ipv4 incoming = {};

	if (tie->key.type != RIFT_TIE_TYPE_PREFIX || !tie->has_prefix)
		return 0;

	incoming.family = AF_INET;
	incoming.prefix = tie->prefix;
	incoming.prefixlen = tie->prefixlen;
	apply_mask_ipv4(&incoming);

	for (ALL_LIST_ELEMENTS_RO(routes, node, route)) {
		if (route->originator != tie->key.originator)
			continue;
		if (route->p.prefixlen != incoming.prefixlen)
			continue;
		if (route->p.prefix.s_addr != incoming.prefix.s_addr)
			continue;

		route->metric = tie->metric;
		route->source_direction = tie->source_direction;
		route->self_originated = tie->self_originated;
		route->updated_at = tie->updated_at;
		return 0;
	}

	route = XCALLOC(MTYPE_TMP, sizeof(*route));
	route->p = incoming;
	route->metric = tie->metric;
	route->originator = tie->key.originator;
	route->source_direction = tie->source_direction;
	route->self_originated = tie->self_originated;
	route->updated_at = tie->updated_at;
	listnode_add(routes, route);
	return 0;
}

static void rift_routes_recompute_now(void)
{
	struct listnode *node;
	struct listnode *next;
	struct rift_route *route;

	if (!rift.routes)
		return;

	for (ALL_LIST_ELEMENTS(rift.routes, node, next, route)) {
		list_delete_node(rift.routes, node);
		XFREE(MTYPE_TMP, route);
	}

	rift_tie_db_foreach(&rift.tie_db, rift_route_recompute_cb, rift.routes);
	rift_zebra_sync_routes();
}

static void rift_recompute_timer(struct event *thread)
{
	(void)thread;
	rift.t_recompute = NULL;
	rift_routes_recompute_now();
}

static void rift_routes_recompute(void)
{
	if (rift.recompute_delay_ms == 0) {
		event_cancel(&rift.t_recompute);
		rift_routes_recompute_now();
		return;
	}

	if (rift.t_recompute)
		return;

	event_add_timer_msec(master, rift_recompute_timer, NULL,
			     rift.recompute_delay_ms, &rift.t_recompute);
}

static void rift_zebra_init(void)
{
	rift_zclient = zclient_new(master, &zclient_options_default, NULL, 0);
	if (!rift_zclient)
		return;
	zclient_init(rift_zclient, ZEBRA_ROUTE_RIFT, 0, &rift_privs);
	zclient_start(rift_zclient);
}

static void rift_zebra_finish(void)
{
	if (!rift_zclient)
		return;

	zclient_stop(rift_zclient);
	zclient_free(rift_zclient);
	rift_zclient = NULL;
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
		.source_direction = RIFT_DIR_INVALID,
		.has_source_peer = false,
		.source_peer_addr = {},
		.updated_at = time(NULL),
	};
	enum rift_tie_update_action action;

	(void)rift_tie_db_upsert(&rift.tie_db, &tie, &action);
	if (action != RIFT_TIE_ACT_IGNORE) {
		rift_routes_recompute();
		rift_flood_tie_northbound(&tie, NULL);
	}
}

static void rift_tie_prefix_self_update(const struct rift_local_prefix *lp)
{
	struct rift_tie tie = {
		.key =
			{
				.originator = rift.local_node_id,
				.type = RIFT_TIE_TYPE_PREFIX,
				.tie_nr = rift_prefix_tie_nr(&lp->p),
			},
		.seq = lp->seq,
		.lifetime = 1800,
		.level = rift.local_level,
		.has_prefix = true,
		.prefix = lp->p.prefix,
		.prefixlen = lp->p.prefixlen,
		.metric = lp->metric,
		.self_originated = true,
		.source_direction = RIFT_DIR_INVALID,
		.has_source_peer = false,
		.source_peer_addr = {},
		.updated_at = time(NULL),
	};
	enum rift_tie_update_action action;

	(void)rift_tie_db_upsert(&rift.tie_db, &tie, &action);
	if (action != RIFT_TIE_ACT_IGNORE) {
		rift_routes_recompute();
		rift_flood_prefix_tie_directional(&tie, NULL);
	}
}

static void rift_local_prefixes_reoriginate(void)
{
	struct listnode *node;
	struct rift_local_prefix *lp;

	if (!rift.local_prefixes)
		return;

	for (ALL_LIST_ELEMENTS_RO(rift.local_prefixes, node, lp)) {
		lp->seq = ++rift.self_tie_seq;
		rift_tie_prefix_self_update(lp);
	}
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
		.source_direction = source_peer ? source_peer->direction
						: RIFT_DIR_INVALID,
		.has_source_peer = source_peer != NULL,
		.source_peer_addr = source_peer ? source_peer->addr
						: (struct in_addr){},
		.updated_at = time(NULL),
	};
	enum rift_tie_update_action action;

	(void)rift_tie_db_upsert(&rift.tie_db, &tie, &action);
	if (action != RIFT_TIE_ACT_IGNORE) {
		rift_routes_recompute();
		rift_flood_tie_northbound(&tie, source_peer);
	}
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

static struct rift_sb_adv *rift_sb_adv_lookup(struct in_addr peer_addr,
					      const struct rift_tie_key *key)
{
	struct listnode *node;
	struct rift_sb_adv *adv;

	if (!rift.sb_adv || !key)
		return NULL;

	for (ALL_LIST_ELEMENTS_RO(rift.sb_adv, node, adv)) {
		if (adv->peer_addr.s_addr != peer_addr.s_addr)
			continue;
		if (rift_tie_key_equal(&adv->tie_key, key))
			return adv;
	}

	return NULL;
}

static bool rift_sb_adv_is_marked(struct in_addr peer_addr,
				  const struct rift_tie *tie)
{
	if (!tie)
		return false;
	return rift_sb_adv_lookup(peer_addr, &tie->key) != NULL;
}

static void rift_sb_adv_mark(struct in_addr peer_addr, const struct rift_tie *tie)
{
	struct rift_sb_adv *adv;

	if (!tie)
		return;
	if (!rift.sb_adv)
		rift.sb_adv = list_new();

	adv = rift_sb_adv_lookup(peer_addr, &tie->key);
	if (adv)
		return;

	adv = XCALLOC(MTYPE_TMP, sizeof(*adv));
	adv->peer_addr = peer_addr;
	adv->tie_key = tie->key;
	listnode_add(rift.sb_adv, adv);
}

static void rift_sb_adv_unmark(struct in_addr peer_addr, const struct rift_tie *tie)
{
	struct rift_sb_adv *adv;

	if (!tie)
		return;

	adv = rift_sb_adv_lookup(peer_addr, &tie->key);
	if (!adv)
		return;

	listnode_delete(rift.sb_adv, adv);
	XFREE(MTYPE_TMP, adv);
}

static void rift_purge_southbound_adv_tie(const struct rift_tie_key *key)
{
	struct listnode *node;
	struct listnode *next;
	struct rift_sb_adv *adv;

	if (!rift.sb_adv || !key)
		return;

	for (ALL_LIST_ELEMENTS(rift.sb_adv, node, next, adv)) {
		if (!rift_tie_key_equal(&adv->tie_key, key))
			continue;
		list_delete_node(rift.sb_adv, node);
		XFREE(MTYPE_TMP, adv);
	}
}

static void rift_purge_southbound_adv_peer(struct in_addr peer_addr)
{
	struct listnode *node;
	struct listnode *next;
	struct rift_sb_adv *adv;

	if (!rift.sb_adv)
		return;

	for (ALL_LIST_ELEMENTS(rift.sb_adv, node, next, adv)) {
		if (adv->peer_addr.s_addr != peer_addr.s_addr)
			continue;
		list_delete_node(rift.sb_adv, node);
		XFREE(MTYPE_TMP, adv);
	}
}

static size_t rift_dynamic_peer_count(void)
{
	struct listnode *node;
	struct rift_peer *peer;
	size_t count = 0;

	if (!rift.peers)
		return 0;

	for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
		if (peer->dynamic)
			count++;
	}

	return count;
}

static size_t rift_configured_peer_count(void)
{
	struct listnode *node;
	struct rift_peer *peer;
	size_t count = 0;

	if (!rift.peers)
		return 0;

	for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
		if (!peer->dynamic)
			count++;
	}

	return count;
}

static struct rift_peer *rift_peer_add(struct in_addr addr, bool dynamic)
{
	struct rift_peer *peer;

	if (!rift.peers)
		rift.peers = list_new();

	peer = XCALLOC(MTYPE_TMP, sizeof(*peer));
	peer->addr = addr;
	peer->direction = RIFT_DIR_INVALID;
	peer->lie_state = RIFT_LIE_ONE_WAY;
	peer->last_lie_reason = RIFT_LIE_REASON_NONE;
	peer->lie_state_since = time(NULL);
	peer->dynamic = dynamic;
	listnode_add(rift.peers, peer);
	return peer;
}

static struct rift_peer *rift_peer_lookup_or_add_dynamic(struct in_addr addr)
{
	struct rift_peer *peer;

	peer = rift_peer_lookup(addr);
	if (peer)
		return peer;
	if (!rift.ztp_enabled)
		return NULL;
	if (rift_dynamic_peer_count() >= rift.ztp_max_dynamic_peers)
		return NULL;

	/* ZTP scaffolding:
	 * discover peers from incoming LIE hellos so explicit peer CLI is not
	 * required for adjacency bring-up in controlled lab environments.
	 */
	return rift_peer_add(addr, true);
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
	ssize_t rv;

	dst.sin_family = AF_INET;
	dst.sin_addr = peer->addr;
	dst.sin_port = htons(RIFT_LIE_UDP_PORT);

	if (tie->key.type == RIFT_TIE_TYPE_PREFIX && tie->has_prefix) {
		struct rift_tie_prefix_wire pkt = {
			.magic = htonl(RIFT_TIE_MAGIC),
			.version = RIFT_TIE_VERSION,
			.tie_type = (uint8_t)tie->key.type,
			.level = htons(tie->level),
			.originator = htonl(tie->key.originator),
			.tie_nr = htonl(tie->key.tie_nr),
			.seq = htonl(tie->seq),
			.lifetime = htonl(tie->lifetime),
			.prefix = tie->prefix.s_addr,
			.prefixlen = tie->prefixlen,
			.reserved0 = 0,
			.reserved1 = 0,
			.metric = htonl(tie->metric),
		};

		rv = sendto(rift.sock, &pkt, sizeof(pkt), 0,
			    (struct sockaddr *)&dst, sizeof(dst));
		if (rv != (ssize_t)sizeof(pkt))
			return -1;
	} else {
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

		rv = sendto(rift.sock, &pkt, sizeof(pkt), 0,
			    (struct sockaddr *)&dst, sizeof(dst));
		if (rv != (ssize_t)sizeof(pkt))
			return -1;
	}

	peer->tie_tx_count++;
	rift.tie_flood_tx_count++;
	return 0;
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

static void rift_flood_tie_southbound(const struct rift_tie *tie,
				      const struct rift_peer *except_peer)
{
	struct listnode *node;
	struct rift_peer *peer;

	if (rift.sock < 0)
		return;

	for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
		if (except_peer && peer == except_peer)
			continue;
		if (!rift_should_flood_prefix_tie_to_neighbor(peer->direction,
							      peer->is_up))
			continue;
		(void)rift_send_tie_to(tie, peer);
	}
}

static bool rift_should_advertise_prefix_to_southbound_peer(
	const struct rift_tie *tie, const struct rift_peer *source_peer,
	const struct rift_peer *target_peer)
{
	if (!tie || !target_peer)
		return false;
	if (target_peer->direction != RIFT_DIR_SOUTHBOUND || !target_peer->is_up)
		return false;
	if (source_peer && source_peer == target_peer)
		return false;
	if (tie->lifetime == 0)
		return false;

	if (tie->self_originated)
		return rift.local_level > rift.leaf_level;

	return rift_should_flood_learned_prefix_southbound(
		tie->source_direction, rift_prefix_is_covered_by_local_aggregate(tie));
}

static void rift_sync_prefix_tie_southbound(const struct rift_tie *tie,
					    const struct rift_peer *source_peer)
{
	struct listnode *node;
	struct rift_peer *peer;

	if (!tie || tie->key.type != RIFT_TIE_TYPE_PREFIX || !tie->has_prefix ||
	    rift.sock < 0)
		return;

	for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
		struct rift_tie withdraw = *tie;
		bool should_adv;
		bool was_adv;

		if (peer->direction != RIFT_DIR_SOUTHBOUND || !peer->is_up)
			continue;
		if (source_peer && source_peer == peer)
			continue;

		should_adv = rift_should_advertise_prefix_to_southbound_peer(
			tie, source_peer, peer);
		was_adv = rift_sb_adv_is_marked(peer->addr, tie);

		if (should_adv) {
			(void)rift_send_tie_to(tie, peer);
			rift_sb_adv_mark(peer->addr, tie);
			continue;
		}

		/* Negative disaggregation:
		 * explicitly withdraw a previously-advertised specific when
		 * policy changes from advertise->suppress.
		 */
		if (!was_adv)
			continue;
		withdraw.lifetime = 0;
		(void)rift_send_tie_to(&withdraw, peer);
		rift_sb_adv_unmark(peer->addr, tie);
	}
}

static void rift_flood_prefix_tie_directional(const struct rift_tie *tie,
					      const struct rift_peer *source_peer)
{
	if (!source_peer) {
		/* RFC 9692 Section 6.4:
		 * leaves advertise local specifics northbound; higher-level
		 * nodes advertise local summaries/defaults southbound.
		 */
		if (rift.local_level == rift.leaf_level)
			rift_flood_tie_northbound(tie, NULL);
		else
			rift_sync_prefix_tie_southbound(tie, NULL);
		return;
	}

	if (source_peer->direction == RIFT_DIR_SOUTHBOUND) {
		/* Learned from below: always propagate northbound.
		 * Southbound specifics are only sent as disaggregation when
		 * no local aggregate covers this prefix.
		 */
		rift_flood_tie_northbound(tie, source_peer);
		rift_sync_prefix_tie_southbound(tie, source_peer);
		return;
	}

	if (source_peer->direction == RIFT_DIR_NORTHBOUND) {
		/* Learned from above: advertise specifics southbound only as
		 * positive disaggregation.
		 */
		rift_sync_prefix_tie_southbound(tie, source_peer);
		return;
	}

	/* East-west handling is deferred in this scaffolding phase. */
}

static bool rift_prefix_is_covered_by_local_aggregate(const struct rift_tie *tie)
{
	struct listnode *node;
	struct rift_tie *candidate;
	uint32_t prefix;

	if (!tie || tie->key.type != RIFT_TIE_TYPE_PREFIX || !tie->has_prefix)
		return false;

	if (!rift.tie_db.ties)
		return false;

	prefix = ntohl(tie->prefix.s_addr);
	for (ALL_LIST_ELEMENTS_RO(rift.tie_db.ties, node, candidate)) {
		uint32_t agg;
		uint32_t mask;

		if (candidate->key.type != RIFT_TIE_TYPE_PREFIX)
			continue;
		if (!candidate->has_prefix || !candidate->self_originated)
			continue;
		if (candidate->prefixlen >= tie->prefixlen)
			continue;

		agg = ntohl(candidate->prefix.s_addr);
		mask = (candidate->prefixlen == 0)
			       ? 0
			       : (0xFFFFFFFFu << (32 - candidate->prefixlen));
		if ((agg & mask) == (prefix & mask))
			return true;
	}

	return false;
}

struct rift_prefix_replay_ctx {
	struct rift_peer *peer;
};

static int rift_prefix_replay_cb(const struct rift_tie *tie, void *arg)
{
	struct rift_prefix_replay_ctx *ctx = arg;

	if (tie->key.type != RIFT_TIE_TYPE_PREFIX || !tie->has_prefix)
		return 0;

	/* Replay only what the peer should receive by direction. */
	if (ctx->peer->direction == RIFT_DIR_NORTHBOUND) {
		if (tie->self_originated && rift.local_level == rift.leaf_level)
			(void)rift_send_tie_to(tie, ctx->peer);
		else if (!tie->self_originated &&
			 tie->source_direction == RIFT_DIR_SOUTHBOUND)
			(void)rift_send_tie_to(tie, ctx->peer);
		return 0;
	}

	if (ctx->peer->direction == RIFT_DIR_SOUTHBOUND) {
		if (tie->self_originated && rift.local_level > rift.leaf_level) {
			(void)rift_send_tie_to(tie, ctx->peer);
			rift_sb_adv_mark(ctx->peer->addr, tie);
		} else if (!tie->self_originated &&
			   rift_should_flood_learned_prefix_southbound(
				   tie->source_direction,
				   rift_prefix_is_covered_by_local_aggregate(tie))) {
			(void)rift_send_tie_to(tie, ctx->peer);
			rift_sb_adv_mark(ctx->peer->addr, tie);
		}
		return 0;
	}

	return 0;
}

static void rift_replay_prefix_ties_to_peer(struct rift_peer *peer)
{
	struct rift_prefix_replay_ctx ctx = {.peer = peer};

	if (rift.sock < 0 || !peer || !peer->is_up)
		return;

	rift_tie_db_foreach(&rift.tie_db, rift_prefix_replay_cb, &ctx);
}

static int rift_reconcile_learned_prefix_cb(const struct rift_tie *tie, void *arg)
{
	(void)arg;

	if (tie->key.type != RIFT_TIE_TYPE_PREFIX || !tie->has_prefix)
		return 0;
	rift_sync_prefix_tie_southbound(tie, NULL);
	return 0;
}

static void rift_reconcile_learned_prefix_ties_southbound(void)
{
	rift_tie_db_foreach(&rift.tie_db, rift_reconcile_learned_prefix_cb, NULL);
}

static void rift_purge_peer_learned_ties(const struct rift_peer *peer)
{
	struct listnode *node;
	struct listnode *next;
	struct rift_tie *tie;
	bool removed_any = false;

	if (!peer || !rift.tie_db.ties)
		return;

	for (ALL_LIST_ELEMENTS(rift.tie_db.ties, node, next, tie)) {
		struct rift_tie withdraw;

		if (!tie->has_source_peer)
			continue;
		if (tie->source_peer_addr.s_addr != peer->addr.s_addr)
			continue;

		withdraw = *tie;
		withdraw.lifetime = 0;
		list_delete_node(rift.tie_db.ties, node);
		XFREE(MTYPE_TMP, tie);
		removed_any = true;

		/* Flood withdrawals both ways to avoid stale copies while this
		 * scaffold lacks full TIDE/TIRE synchronization.
		 */
		if (withdraw.key.type == RIFT_TIE_TYPE_PREFIX) {
			rift_flood_tie_northbound(&withdraw, NULL);
			rift_flood_tie_southbound(&withdraw, NULL);
			rift_purge_southbound_adv_tie(&withdraw.key);
		} else if (withdraw.key.type == RIFT_TIE_TYPE_NODE) {
			rift_flood_tie_northbound(&withdraw, NULL);
			rift_flood_tie_southbound(&withdraw, NULL);
		}
	}

	if (removed_any)
		rift_routes_recompute();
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
				/* Neighbor may restart with a new sequence base after
				 * hold expiry; clear replay baseline so adjacency can
				 * reform.
				 */
				peer->rx_count = 0;
				peer->last_rx_seq = 0;
				rift_peer_set_lie_state(
					peer, RIFT_LIE_ONE_WAY,
					RIFT_LIE_REASON_HOLD_EXPIRED);
			}
			(void)rift_send_hello_to(peer);
		}
	}
	if (rift_tie_db_expire(&rift.tie_db, now) > 0)
		rift_routes_recompute();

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

		if (magic == RIFT_HELLO_MAGIC) {
			struct rift_hello_wire pkt;
			uint32_t rx_seq;

			if (nread != (ssize_t)sizeof(pkt))
				continue;

			memcpy(&pkt, buf, sizeof(pkt));
			if (pkt.version != RIFT_HELLO_VERSION)
				continue;
			peer = rift_peer_lookup_or_add_dynamic(src.sin_addr);
			if (!peer)
				continue;

			rx_seq = ntohl(pkt.tx_seq);
			if (peer->is_up &&
			    rift_should_drop_replay(peer->rx_count,
						    peer->last_rx_seq,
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
			uint8_t tie_type;

			if ((size_t)nread < sizeof(pkt))
				continue;
			peer = rift_peer_lookup(src.sin_addr);
			if (!peer)
				continue;

			memcpy(&pkt, buf, sizeof(pkt));
			if (pkt.version != RIFT_TIE_VERSION)
				continue;
			tie_type = pkt.tie_type;

			tie.key.originator = ntohl(pkt.originator);
			tie.key.type = tie_type;
			tie.key.tie_nr = ntohl(pkt.tie_nr);
			tie.seq = ntohl(pkt.seq);
			tie.lifetime = ntohl(pkt.lifetime);
			tie.level = ntohs(pkt.level);
			tie.has_prefix = false;
			tie.prefix.s_addr = 0;
			tie.prefixlen = 0;
			tie.metric = 0;
			tie.self_originated = false;
			tie.source_direction = peer->direction;
			tie.has_source_peer = true;
			tie.source_peer_addr = peer->addr;
			tie.updated_at = time(NULL);

			if (tie_type == RIFT_TIE_TYPE_NODE) {
				if (nread != (ssize_t)sizeof(pkt))
					continue;
			} else if (tie_type == RIFT_TIE_TYPE_PREFIX) {
				struct rift_tie_prefix_wire prefix_pkt;

				if (nread != (ssize_t)sizeof(prefix_pkt))
					continue;
				memcpy(&prefix_pkt, buf, sizeof(prefix_pkt));
				if (prefix_pkt.prefixlen > IPV4_MAX_BITLEN)
					continue;
				tie.has_prefix = true;
				tie.prefix.s_addr = prefix_pkt.prefix;
				tie.prefixlen = prefix_pkt.prefixlen;
				tie.metric = ntohl(prefix_pkt.metric);
			} else {
				continue;
			}

			peer->tie_rx_count++;
			rift.tie_flood_rx_count++;

			if (tie.lifetime == 0) {
				if (rift_tie_db_remove(&rift.tie_db, &tie.key)) {
					rift_purge_southbound_adv_tie(&tie.key);
					rift_routes_recompute();
				}
				if (tie.key.type == RIFT_TIE_TYPE_PREFIX)
					rift_flood_prefix_tie_directional(&tie, peer);
				continue;
			}

			(void)rift_tie_db_upsert(&rift.tie_db, &tie, &action);
			if (action == RIFT_TIE_ACT_IGNORE) {
				peer->tie_rx_ignored_count++;
				continue;
			}
			rift_routes_recompute();

			if (tie.key.type == RIFT_TIE_TYPE_NODE) {
				/* RFC 9692 Section 6.3.1:
				 * accepted node TIEs are propagated northbound.
				 */
				rift_flood_tie_northbound(&tie, peer);
			} else if (tie.key.type == RIFT_TIE_TYPE_PREFIX) {
				/* RFC 9692 Section 6.4:
				 * accepted prefix information is propagated according
				 * to source direction.
				 */
				rift_flood_prefix_tie_directional(&tie, peer);
			}
			continue;
		}
	}

	event_add_read(master, rift_rx_read, NULL, rift.sock, &rift.t_read);
}

void rift_protocol_init(void)
{
	if (!rift.peers)
		rift.peers = list_new();
	if (!rift.node_names)
		rift.node_names = list_new();
	if (!rift.sb_adv)
		rift.sb_adv = list_new();
	if (!rift.local_prefixes)
		rift.local_prefixes = list_new();
	if (!rift.routes)
		rift.routes = list_new();
	if (!rift.fib_routes)
		rift.fib_routes = list_new();
	rift_tie_db_init(&rift.tie_db);
	rift_zebra_init();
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
	struct rift_local_prefix *lp;
	struct rift_route *route;
	struct rift_fib_route *fib;
	struct rift_node_name *name_entry;
	struct rift_sb_adv *sb_adv;

	event_cancel(&rift.t_read);
	event_cancel(&rift.t_hello);
	event_cancel(&rift.t_recompute);

	if (rift.sock >= 0) {
		close(rift.sock);
		rift.sock = -1;
	}

	if (rift.peers) {
		for (ALL_LIST_ELEMENTS(rift.peers, node, next, peer))
			XFREE(MTYPE_TMP, peer);
		list_delete(&rift.peers);
	}
	if (rift.node_names) {
		for (ALL_LIST_ELEMENTS(rift.node_names, node, next, name_entry))
			XFREE(MTYPE_TMP, name_entry);
		list_delete(&rift.node_names);
	}
	if (rift.sb_adv) {
		for (ALL_LIST_ELEMENTS(rift.sb_adv, node, next, sb_adv))
			XFREE(MTYPE_TMP, sb_adv);
		list_delete(&rift.sb_adv);
	}
	if (rift.local_prefixes) {
		for (ALL_LIST_ELEMENTS(rift.local_prefixes, node, next, lp))
			XFREE(MTYPE_TMP, lp);
		list_delete(&rift.local_prefixes);
	}
	if (rift.routes) {
		for (ALL_LIST_ELEMENTS(rift.routes, node, next, route))
			XFREE(MTYPE_TMP, route);
		list_delete(&rift.routes);
	}
	if (rift.fib_routes) {
		for (ALL_LIST_ELEMENTS_RO(rift.fib_routes, node, fib))
			rift_zebra_send_route(&fib->p, 0, fib->nexthops,
					      fib->nexthop_num, ZEBRA_ROUTE_DELETE);
		rift_fib_routes_clear();
		list_delete(&rift.fib_routes);
	}
	rift_tie_db_finish(&rift.tie_db);
	rift_zebra_finish();
}

void rift_set_local_node_id(uint32_t node_id)
{
	rift.local_node_id = node_id;
	rift_tie_self_update();
	rift_local_prefixes_reoriginate();
}

void rift_set_local_level(uint8_t level)
{
	rift.local_level = level;
	rift_tie_self_update();
	rift_local_prefixes_reoriginate();
	rift_reconcile_learned_prefix_ties_southbound();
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

void rift_set_recompute_delay(uint32_t delay_ms)
{
	rift.recompute_delay_ms = delay_ms;
	rift_routes_recompute();
}

void rift_set_withdraw_on_peer_down(bool enabled)
{
	rift.withdraw_on_peer_down = enabled;
}

void rift_set_ztp_enabled(bool enabled)
{
	struct listnode *node;
	struct listnode *next;
	struct rift_peer *peer;

	if (rift.ztp_enabled == enabled)
		return;
	rift.ztp_enabled = enabled;
	if (enabled || !rift.peers)
		return;

	/* ZTP disabled: remove auto-discovered peers to return to explicit
	 * configuration-only operation.
	 */
	for (ALL_LIST_ELEMENTS(rift.peers, node, next, peer)) {
		if (!peer->dynamic)
			continue;
		rift_purge_southbound_adv_peer(peer->addr);
		if (peer->is_up && rift.withdraw_on_peer_down)
			rift_purge_peer_learned_ties(peer);
		list_delete_node(rift.peers, node);
		XFREE(MTYPE_TMP, peer);
	}
	rift_zebra_sync_routes();
}

void rift_set_ztp_max_dynamic_peers(uint16_t max_peers)
{
	rift.ztp_max_dynamic_peers = max_peers;
}

int rift_peer_set(struct in_addr addr, bool present)
{
	struct rift_peer *peer;

	peer = rift_peer_lookup(addr);
	if (present) {
		if (peer) {
			peer->dynamic = false;
			return 0;
		}
		peer = rift_peer_add(addr, false);
		rift_zebra_sync_routes();
		return 0;
	}

	if (!peer)
		return 0;

	if (peer->is_up && rift.withdraw_on_peer_down)
		rift_purge_peer_learned_ties(peer);
	rift_purge_southbound_adv_peer(peer->addr);
	listnode_delete(rift.peers, peer);
	XFREE(MTYPE_TMP, peer);
	rift_zebra_sync_routes();
	return 0;
}

int rift_local_prefix_set(const struct prefix_ipv4 *p, uint32_t metric,
			  bool present)
{
	struct rift_local_prefix *lp;
	struct prefix_ipv4 normalized = *p;

	if (!rift.local_prefixes)
		rift.local_prefixes = list_new();

	apply_mask_ipv4(&normalized);
	lp = rift_local_prefix_lookup(&normalized);

	if (present) {
		if (!lp) {
			lp = XCALLOC(MTYPE_TMP, sizeof(*lp));
			lp->p = normalized;
			listnode_add(rift.local_prefixes, lp);
		}
		lp->metric = metric;
		lp->seq = ++rift.self_tie_seq;
		rift_tie_prefix_self_update(lp);
		rift_reconcile_learned_prefix_ties_southbound();
		return 0;
	}

	if (!lp)
		return 0;

	{
		struct rift_tie tie = {
			.key =
				{
					.originator = rift.local_node_id,
					.type = RIFT_TIE_TYPE_PREFIX,
					.tie_nr = rift_prefix_tie_nr(&lp->p),
				},
			.seq = ++rift.self_tie_seq,
			.lifetime = 0,
			.level = rift.local_level,
			.has_prefix = true,
			.prefix = lp->p.prefix,
			.prefixlen = lp->p.prefixlen,
			.metric = 0,
			.self_originated = true,
			.source_direction = RIFT_DIR_INVALID,
			.has_source_peer = false,
			.source_peer_addr = {},
			.updated_at = time(NULL),
		};

		(void)rift_tie_db_remove(&rift.tie_db, &tie.key);
		rift_routes_recompute();
		rift_flood_prefix_tie_directional(&tie, NULL);
		rift_reconcile_learned_prefix_ties_southbound();
	}

	listnode_delete(rift.local_prefixes, lp);
	XFREE(MTYPE_TMP, lp);
	return 0;
}

int rift_node_name_set(uint32_t node_id, const char *name, bool present)
{
	struct rift_node_name *entry;

	if (!rift.node_names)
		rift.node_names = list_new();

	entry = rift_node_name_lookup(node_id);

	if (!present) {
		if (!entry)
			return 0;
		listnode_delete(rift.node_names, entry);
		XFREE(MTYPE_TMP, entry);
		return 0;
	}

	if (!name || !*name)
		return -1;

	if (!entry) {
		entry = XCALLOC(MTYPE_TMP, sizeof(*entry));
		entry->node_id = node_id;
		listnode_add(rift.node_names, entry);
	}

	strlcpy(entry->name, name, sizeof(entry->name));
	return 0;
}

void rift_show_status(struct vty *vty)
{
	size_t peers = rift_configured_peer_count();
	size_t dyn_peers = rift_dynamic_peer_count();
	size_t local_prefixes = rift.local_prefixes ? listcount(rift.local_prefixes) : 0;
	size_t routes = rift.routes ? listcount(rift.routes) : 0;

	vty_out(vty, "RIFT status\n");
	vty_out(vty, "  local-node-id: %" PRIu32 "\n", rift.local_node_id);
	vty_out(vty, "  local-level: %u\n", rift.local_level);
	vty_out(vty, "  leaf-level: %u\n", rift.leaf_level);
	vty_out(vty, "  hello-interval: %u\n", rift.hello_interval);
	vty_out(vty, "  hold-time: %u\n", rift.hold_time);
	vty_out(vty, "  recompute-delay-ms: %" PRIu32 "\n",
		rift.recompute_delay_ms);
	vty_out(vty, "  withdraw-on-peer-down: %s\n",
		rift.withdraw_on_peer_down ? "enabled" : "disabled");
	vty_out(vty, "  ztp: %s\n", rift.ztp_enabled ? "enabled" : "disabled");
	vty_out(vty, "  ztp-max-dynamic-peers: %u\n",
		rift.ztp_max_dynamic_peers);
	vty_out(vty, "  ztp-dynamic-peers: %zu\n", dyn_peers);
	vty_out(vty, "  lie-udp-port: %u\n", RIFT_LIE_UDP_PORT);
	vty_out(vty, "  udp-socket: %s\n", rift.sock >= 0 ? "up" : "down");
	vty_out(vty, "  zebra-client: %s\n",
		(rift_zclient && rift_zclient->sock >= 0) ? "up" : "down");
	vty_out(vty, "  configured-peers: %zu\n", peers);
	vty_out(vty, "  local-prefixes: %zu\n", local_prefixes);
	vty_out(vty, "  routes: %zu\n", routes);
	vty_out(vty, "  tie-db-entries: %zu\n", rift_tie_db_count(&rift.tie_db));
	vty_out(vty, "  tie-db-expired: %" PRIu32 "\n", rift.tie_db.expire_count);
	vty_out(vty, "  tie-flood tx/rx: %" PRIu32 "/%" PRIu32 "\n",
		rift.tie_flood_tx_count, rift.tie_flood_rx_count);
}

void rift_show_routes(struct vty *vty)
{
	struct listnode *node;
	struct rift_route *route;
	time_t now = time(NULL);
	char prefixbuf[INET_ADDRSTRLEN];
	const char *dir;

	vty_out(vty, "RIFT routes (prefix TIE view)\n");
	vty_out(vty, "  entries: %zu\n", rift.routes ? listcount(rift.routes) : 0);
	vty_out(vty, "%-18s %-8s %-10s %-10s %-8s\n", "Prefix", "Metric",
		"Originator", "Dir", "Age");

	if (!rift.routes)
		return;

	for (ALL_LIST_ELEMENTS_RO(rift.routes, node, route)) {
		switch (route->source_direction) {
		case RIFT_DIR_NORTHBOUND:
			dir = "North";
			break;
		case RIFT_DIR_SOUTHBOUND:
			dir = "South";
			break;
		case RIFT_DIR_EAST_WEST:
			dir = "EastWest";
			break;
		default:
			dir = "-";
			break;
		}
		inet_ntop(AF_INET, &route->p.prefix, prefixbuf, sizeof(prefixbuf));
		vty_out(vty,
			"%-18s/%-2u %-8" PRIu32 " %-10" PRIu32 " %-10s %-8ld%s\n",
			prefixbuf, route->p.prefixlen, route->metric,
			route->originator, dir, (long)(now - route->updated_at),
			route->self_originated ? " self" : "");
	}
}

void rift_show_config(struct vty *vty)
{
	struct listnode *node;
	struct rift_peer *peer;
	struct rift_local_prefix *lp;
	struct rift_node_name *name_entry;
	char pbuf[INET_ADDRSTRLEN];

	vty_out(vty, "!\n");
	vty_out(vty, "rift local-node-id %" PRIu32 "\n", rift.local_node_id);
	vty_out(vty, "rift local-level %u\n", rift.local_level);
	vty_out(vty, "rift leaf-level %u\n", rift.leaf_level);
	vty_out(vty, "rift hello-interval %u\n", rift.hello_interval);
	vty_out(vty, "rift hold-time %u\n", rift.hold_time);
	vty_out(vty, "rift recompute-delay %u\n", rift.recompute_delay_ms);
	if (!rift.withdraw_on_peer_down)
		vty_out(vty, "no rift withdraw-on-peer-down\n");
	if (rift.ztp_enabled)
		vty_out(vty, "rift ztp\n");
	vty_out(vty, "rift ztp max-dynamic-peers %u\n",
		rift.ztp_max_dynamic_peers);

	if (rift.peers) {
		for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
			if (peer->dynamic)
				continue;
			inet_ntop(AF_INET, &peer->addr, pbuf, sizeof(pbuf));
			vty_out(vty, "rift peer %s\n", pbuf);
		}
	}
	if (rift.node_names) {
		for (ALL_LIST_ELEMENTS_RO(rift.node_names, node, name_entry))
			vty_out(vty, "rift node-name %" PRIu32 " %s\n",
				name_entry->node_id, name_entry->name);
	}

	if (rift.local_prefixes) {
		for (ALL_LIST_ELEMENTS_RO(rift.local_prefixes, node, lp)) {
			inet_ntop(AF_INET, &lp->p.prefix, pbuf, sizeof(pbuf));
			vty_out(vty, "rift prefix %s/%u\n", pbuf,
				lp->p.prefixlen);
		}
	}
}

void rift_show_neighbors(struct vty *vty)
{
	struct listnode *node;
	struct rift_peer *peer;
	time_t now = time(NULL);
	char addr[INET_ADDRSTRLEN];
	char node_name[96];
	const char *dir;

	if (!rift.peers || listcount(rift.peers) == 0) {
		vty_out(vty, "No RIFT peers configured.\n");
		return;
	}

	vty_out(vty, "%-16s %-10s %-8s %-8s %-8s %-18s %-10s %-10s %-8s\n",
		"Peer", "LIEState", "Adj", "Tx", "Rx", "Node", "Level",
		"Direction", "Source");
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
			"%-16s %-10s %-8s %-8" PRIu32 " %-8" PRIu32
			" %-18s %-10u %-10s %-8s",
			addr, rift_lie_state_name(peer->lie_state),
			peer->is_up ? "Up" : "Down", peer->tx_count, peer->rx_count,
			rift_neighbor_name_display(peer, node_name, sizeof(node_name)),
			peer->last_rx_level, dir,
			peer->dynamic ? "dynamic" : "config");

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
	char node_name[96];

	if (!rift.peers || listcount(rift.peers) == 0) {
		vty_out(vty, "No RIFT peers configured.\n");
		return;
	}

	for (ALL_LIST_ELEMENTS_RO(rift.peers, node, peer)) {
		inet_ntop(AF_INET, &peer->addr, addr, sizeof(addr));
		vty_out(vty, "Peer %s\n", addr);
		vty_out(vty, "  state: %s\n", peer->is_up ? "Up" : "Down");
		vty_out(vty, "  source: %s\n",
			peer->dynamic ? "dynamic-ztp" : "configured");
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
		vty_out(vty, "  remote-node-name: %s\n",
			rift_neighbor_name_display(peer, node_name,
						 sizeof(node_name)));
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
	rift_tie_db_show(vty, &rift.tie_db, detail, rift_tie_origin_name_display,
			 NULL);
}
